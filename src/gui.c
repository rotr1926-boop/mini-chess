#define _POSIX_C_SOURCE 200809L

/*
 * mini-chess-gui - SDL2 graphical front end for the mini-chess engine.
 *
 * Architecture:
 *   - gui_logic.c   pure board/click/SAN/status/UCI-line parsing logic
 *   - gui_engine.c  fork/pipe UCI subprocess wrapper (non-blocking reads)
 *   - gui.c         SDL2 + SDL2_ttf rendering, event loop, demo/script modes
 *
 * The GUI never duplicates chess rules: legal moves, make/unmake, check and
 * draw detection all come from the engine's shared rules core.  The engine
 * itself is a separate ./mini-chess process spoken to over UCI on a pipe.
 */
#include "gui_logic.h"
#include "gui_engine.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <SDL_image.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FONT_MAX_SIZE 96
#define TEXT_CACHE_MAX 768
#define SHAPE_CACHE_MAX 512
#define STATE_BUF_MAX 4096

/* ------------------------------------------------------------------ */
/* Theme                                                               */
/* ------------------------------------------------------------------ */

static const SDL_Color COL_BG = {18, 21, 29, 255};
static const SDL_Color COL_PANEL = {28, 33, 45, 255};
static const SDL_Color COL_PANEL_LINE = {44, 53, 70, 255};
static const SDL_Color COL_CARD = {23, 28, 38, 255};
static const SDL_Color COL_CARD_LINE = {38, 46, 62, 255};
static const SDL_Color COL_TEXT = {243, 237, 226, 255};
static const SDL_Color COL_TEXT_DIM = {139, 148, 168, 255};
static const SDL_Color COL_TEXT_FAINT = {101, 111, 131, 255};
static const SDL_Color COL_ACCENT = {58, 140, 124, 255};
static const SDL_Color COL_ACCENT_HOVER = {68, 158, 140, 255};
static const SDL_Color COL_ACCENT_LINE = {92, 186, 164, 255};
static const SDL_Color COL_AMBER = {246, 196, 83, 255};
static const SDL_Color COL_BTN = {34, 41, 54, 255};
static const SDL_Color COL_BTN_HOVER = {44, 54, 72, 255};
static const SDL_Color COL_BTN_LINE = {48, 58, 76, 255};
static const SDL_Color COL_BTN_LINE_HOVER = {72, 90, 118, 255};
static const SDL_Color COL_BTN_OFF = {25, 30, 40, 255};
static const SDL_Color COL_BTN_OFF_LINE = {32, 39, 52, 255};
static const SDL_Color COL_BTN_OFF_TEXT = {96, 105, 122, 255};
static const SDL_Color COL_SQ_LIGHT = {240, 226, 203, 255};
static const SDL_Color COL_SQ_DARK = {170, 118, 88, 255};
static const SDL_Color COL_DOT = {22, 24, 30, 80};
static const SDL_Color COL_RING = {22, 24, 30, 72};
static const SDL_Color COL_COORD_LIGHT = {98, 67, 46, 215};
static const SDL_Color COL_COORD_DARK = {247, 237, 221, 220};
static const SDL_Color COL_ERROR = {255, 140, 130, 255};
static const SDL_Color COL_THINK = {169, 199, 255, 255};
static const SDL_Color COL_WIN = {143, 227, 176, 255};
static const SDL_Color COL_LOSE = {255, 138, 128, 255};
static const SDL_Color COL_DRAW = {224, 200, 122, 255};
static const SDL_Color COL_CHECK = {255, 193, 94, 255};

/* ------------------------------------------------------------------ */
/* App state                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    int kind; /* 0 = rounded rect / circle, 1 = ring */
    int w, h, rad, thickness;
    uint32_t rgba;
    SDL_Texture *tex;
} ShapeEntry;

typedef struct {
    int size;
    int bold;
    uint32_t rgba;
    char *text;
    SDL_Texture *tex;
    int w, h;
} TextEntry;

typedef enum {
    WAIT_NONE = 0,
    WAIT_IDLE,
    WAIT_MS,
    WAIT_MOVES,
    WAIT_STATUS
} WaitKind;

typedef struct {
    char **lines;
    int nlines;
    int next;
    int wait_kind;
    int wait_arg;
    int wait_line;
    int64_t wait_deadline;
    char wait_substr[128];
    int current_line;
    bool finished;
    bool failed;
    const char *name;
} Script;

typedef struct App {
    SDL_Window *win;
    SDL_Renderer *ren;
    GuiGame g;
    GuiLayout layout;
    GuiEngine eng;
    bool engine_live;
    bool has_engine_arg;
    char *engine_arg;
    int movetime_ms;
    bool movetime_explicit;

    /* CLI options */
    char *fen_arg;
    char *demo_moves;
    char *select_arg;
    char *font_arg;
    char *assets_arg;
    char *screenshot_arg;
    char *script_file;
    char *state_file;
    bool demo_flag;
    bool smoke_flag;

    /* fonts and pieces */
    char font_path[512];
    char bold_path[640];
    int piece_font_size;
    TTF_Font *fonts[FONT_MAX_SIZE + 1][2];
    SDL_Texture *pieces[12];
    char assets_dir[1400];
    bool pieces_from_sprites;
    bool img_started;
    bool img_png;
    SDL_Cursor *cursor_arrow;
    SDL_Cursor *cursor_hand;
    bool hand_cursor;
    int mouse_x, mouse_y;

    /* history scrolling */
    int history_scroll;
    bool history_follow;
    int last_seen_moves;

    /* caches */
    ShapeEntry *shapes;
    int shape_count, shape_cap;
    TextEntry *texts;
    int text_count, text_cap;

    /* engine search bookkeeping */
    bool barrier;
    bool newgame_on_barrier;
    int64_t thinking_since_ms;
    char *cmdbuf;
    size_t cmdbuf_cap;

    /* loop / state file */
    bool quit;
    int exit_code;
    char last_state[STATE_BUF_MAX];
    bool state_written_once;
} App;

static volatile sig_atomic_t g_signal_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_signal_quit = 1;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        if (g_signal_quit) break;
    }
}

static uint32_t color_key(SDL_Color c) {
    return ((uint32_t)c.r << 24) | ((uint32_t)c.g << 16) |
           ((uint32_t)c.b << 8) | (uint32_t)c.a;
}

static SDL_Color with_alpha(SDL_Color c, Uint8 a) {
    c.a = a;
    return c;
}

/* ------------------------------------------------------------------ */
/* Shape cache (anti-aliased rounded rectangles, circles, rings)       */
/* ------------------------------------------------------------------ */

static bool inside_round_rect(double x, double y, int w, int h, double rad) {
    if (x < 0.0 || y < 0.0 || x >= (double)w || y >= (double)h) return false;
    double cx = x;
    double cy = y;
    if (x < rad) cx = rad;
    else if (x > (double)w - rad) cx = (double)w - rad;
    if (y < rad) cy = rad;
    else if (y > (double)h - rad) cy = (double)h - rad;
    double dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= rad * rad + 1e-9;
}

static SDL_Texture *make_shape_texture(SDL_Renderer *ren, int kind, int w, int h,
                                       int rad, int thickness, SDL_Color c) {
    if (w <= 0 || h <= 0) return NULL;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return NULL;
    SDL_FillRect(surf, NULL, 0);
    if (SDL_LockSurface(surf) == 0) {
        Uint32 *px = (Uint32 *)surf->pixels;
        int pitch = surf->pitch / 4;
        double maxr = (double)(w < h ? w : h) / 2.0;
        double orad = (double)rad;
        if (orad > (double)w / 2.0) orad = (double)w / 2.0;
        if (orad > (double)h / 2.0) orad = (double)h / 2.0;
        double inner = maxr - (double)thickness;
        if (inner < 0.0) inner = 0.0;
        const int SS = 4;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int hits = 0;
                if (kind == 0) {
                    for (int sy = 0; sy < SS; sy++) {
                        for (int sx = 0; sx < SS; sx++) {
                            double px_ = (double)x + ((double)sx + 0.5) / SS;
                            double py_ = (double)y + ((double)sy + 0.5) / SS;
                            if (inside_round_rect(px_, py_, w, h, orad)) hits++;
                        }
                    }
                } else {
                    for (int sy = 0; sy < SS; sy++) {
                        for (int sx = 0; sx < SS; sx++) {
                            double px_ = (double)x + ((double)sx + 0.5) / SS - (double)w / 2.0;
                            double py_ = (double)y + ((double)sy + 0.5) / SS - (double)h / 2.0;
                            double d2 = px_ * px_ + py_ * py_;
                            if (d2 <= maxr * maxr && d2 >= inner * inner) hits++;
                        }
                    }
                }
                if (hits > 0) {
                    int cov = hits * 255 / (SS * SS);
                    int alpha = (int)c.a * cov / 255;
                    px[y * pitch + x] = SDL_MapRGBA(surf->format, c.r, c.g, c.b, (Uint8)alpha);
                }
            }
        }
        SDL_UnlockSurface(surf);
    }
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, surf);
    SDL_FreeSurface(surf);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static void free_shape_cache(App *a) {
    for (int i = 0; i < a->shape_count; i++) {
        if (a->shapes[i].tex) SDL_DestroyTexture(a->shapes[i].tex);
    }
    free(a->shapes);
    a->shapes = NULL;
    a->shape_count = a->shape_cap = 0;
}

static SDL_Texture *get_shape(App *a, int kind, int w, int h, int rad,
                              int thickness, SDL_Color c) {
    uint32_t rgba = color_key(c);
    for (int i = 0; i < a->shape_count; i++) {
        ShapeEntry *s = &a->shapes[i];
        if (s->kind == kind && s->w == w && s->h == h && s->rad == rad &&
            s->thickness == thickness && s->rgba == rgba) {
            return s->tex;
        }
    }
    if (a->shape_count >= SHAPE_CACHE_MAX) {
        free_shape_cache(a);
    }
    if (a->shape_count >= a->shape_cap) {
        int newcap = a->shape_cap ? a->shape_cap * 2 : 32;
        ShapeEntry *ns = realloc(a->shapes, (size_t)newcap * sizeof(*ns));
        if (!ns) return NULL;
        a->shapes = ns;
        a->shape_cap = newcap;
    }
    SDL_Texture *tex = make_shape_texture(a->ren, kind, w, h, rad, thickness, c);
    if (!tex) return NULL;
    ShapeEntry *s = &a->shapes[a->shape_count++];
    s->kind = kind;
    s->w = w;
    s->h = h;
    s->rad = rad;
    s->thickness = thickness;
    s->rgba = rgba;
    s->tex = tex;
    return tex;
}

static void draw_round_rect(App *a, int x, int y, int w, int h, int rad, SDL_Color c) {
    if (w <= 0 || h <= 0) return;
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    SDL_Texture *tex = get_shape(a, 0, w, h, rad, 0, c);
    if (!tex) return;
    SDL_Rect dst = {x, y, w, h};
    SDL_RenderCopy(a->ren, tex, NULL, &dst);
}

static void draw_panel(App *a, int x, int y, int w, int h, int rad,
                       SDL_Color fill, SDL_Color border, int t) {
    draw_round_rect(a, x, y, w, h, rad, border);
    draw_round_rect(a, x + t, y + t, w - 2 * t, h - 2 * t, rad - t, fill);
}

static void draw_circle(App *a, int cx, int cy, int r, SDL_Color c) {
    if (r <= 0) return;
    draw_round_rect(a, cx - r, cy - r, 2 * r, 2 * r, r, c);
}

static void draw_ring(App *a, int cx, int cy, int r, int thickness, SDL_Color c) {
    if (r <= 0 || thickness <= 0) return;
    SDL_Texture *tex = get_shape(a, 1, 2 * r, 2 * r, 0, thickness, c);
    if (!tex) return;
    SDL_Rect dst = {cx - r, cy - r, 2 * r, 2 * r};
    SDL_RenderCopy(a->ren, tex, NULL, &dst);
}

/* ------------------------------------------------------------------ */
/* Fonts and text cache                                                */
/* ------------------------------------------------------------------ */

static void free_text_cache(App *a) {
    for (int i = 0; i < a->text_count; i++) {
        if (a->texts[i].tex) SDL_DestroyTexture(a->texts[i].tex);
        free(a->texts[i].text);
    }
    free(a->texts);
    a->texts = NULL;
    a->text_count = a->text_cap = 0;
}

static void close_fonts(App *a) {
    for (int s = 0; s <= FONT_MAX_SIZE; s++) {
        for (int b = 0; b < 2; b++) {
            if (a->fonts[s][b]) {
                TTF_CloseFont(a->fonts[s][b]);
                a->fonts[s][b] = NULL;
            }
        }
    }
}

static TTF_Font *get_font(App *a, int size, bool bold) {
    if (size < 8) size = 8;
    if (size > FONT_MAX_SIZE) size = FONT_MAX_SIZE;
    int bi = bold ? 1 : 0;
    if (!a->fonts[size][bi]) {
        const char *path = bold ? a->bold_path : a->font_path;
        a->fonts[size][bi] = TTF_OpenFont(path, size);
    }
    return a->fonts[size][bi];
}

static TextEntry *get_text_entry(App *a, const char *text, int size, bool bold,
                                 SDL_Color col) {
    uint32_t rgba = color_key(col);
    int bi = bold ? 1 : 0;
    for (int i = 0; i < a->text_count; i++) {
        TextEntry *t = &a->texts[i];
        if (t->size == size && t->bold == bi && t->rgba == rgba &&
            strcmp(t->text, text) == 0) {
            return t;
        }
    }
    if (a->text_count >= TEXT_CACHE_MAX) free_text_cache(a);
    if (a->text_count >= a->text_cap) {
        int newcap = a->text_cap ? a->text_cap * 2 : 64;
        TextEntry *nt = realloc(a->texts, (size_t)newcap * sizeof(*nt));
        if (!nt) return NULL;
        a->texts = nt;
        a->text_cap = newcap;
    }
    TTF_Font *font = get_font(a, size, bold);
    if (!font) return NULL;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, text, col);
    if (!surf) return NULL;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(a->ren, surf);
    int w = surf->w, h = surf->h;
    SDL_FreeSurface(surf);
    if (!tex) return NULL;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    char *copy = strdup(text);
    if (!copy) {
        SDL_DestroyTexture(tex);
        return NULL;
    }
    TextEntry *t = &a->texts[a->text_count++];
    t->size = size;
    t->bold = bi;
    t->rgba = rgba;
    t->text = copy;
    t->tex = tex;
    t->w = w;
    t->h = h;
    return t;
}

/* Truncates UTF-8 text at a code point boundary and appends an ellipsis. */
static void fit_text(App *a, const char *text, int size, bool bold, int maxw,
                     char *out, size_t outsz) {
    if (outsz == 0) return;
    out[0] = '\0';
    TTF_Font *font = get_font(a, size, bold);
    if (!font) return;
    int w = 0, h = 0;
    if (TTF_SizeUTF8(font, text, &w, &h) == 0 && w <= maxw) {
        snprintf(out, outsz, "%s", text);
        return;
    }
    size_t len = strlen(text);
    char buf[512];
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    while (len > 0) {
        len--;
        while (len > 0 && ((unsigned char)text[len] & 0xC0) == 0x80) len--;
        if (len > sizeof(buf) - 8) continue;
        memcpy(buf, text, len);
        memcpy(buf + len, "…", 4); /* 3-byte ellipsis + NUL */
        if (TTF_SizeUTF8(font, buf, &w, &h) == 0 && w <= maxw) {
            snprintf(out, outsz, "%s", buf);
            return;
        }
    }
    snprintf(out, outsz, "…");
}

/* align: 0 = left at x, 1 = centered in box [x, x+maxw], 2 = right-aligned
 * at x + maxw (box width maxw), 3 = right-aligned with right edge at x. */
static int draw_text(App *a, const char *text, int x, int y, int size, bool bold,
                     SDL_Color col, int align, int maxw) {
    if (!text || !*text) return 0;
    const char *draw = text;
    char buf[512];
    if (maxw > 0 && align != 3) {
        fit_text(a, text, size, bold, maxw, buf, sizeof(buf));
        draw = buf;
    } else if (align == 3) {
        draw = text;
    }
    TextEntry *t = get_text_entry(a, draw, size, bold, col);
    if (!t) return 0;
    int px = x;
    if (align == 1) px = x + (maxw - t->w) / 2;
    else if (align == 2) px = x + maxw - t->w;
    else if (align == 3) px = x - t->w;
    SDL_Rect dst = {px, y, t->w, t->h};
    SDL_RenderCopy(a->ren, t->tex, NULL, &dst);
    return t->w;
}

static int draw_text_box_right(App *a, const char *text, int right_x, int y,
                               int size, bool bold, SDL_Color col) {
    return draw_text(a, text, right_x, y, size, bold, col, 3, 0);
}

/* ------------------------------------------------------------------ */
/* Piece textures                                                      */
/* ------------------------------------------------------------------ */

static void composite_mask(SDL_Surface *dst, SDL_Surface *mask, int ox, int oy,
                           SDL_Color col) {
    Uint32 *dp = (Uint32 *)dst->pixels;
    Uint32 *mp = (Uint32 *)mask->pixels;
    int dpitch = dst->pitch / 4;
    int mpitch = mask->pitch / 4;
    for (int y = 0; y < mask->h; y++) {
        int dy = oy + y;
        if (dy < 0 || dy >= dst->h) continue;
        for (int x = 0; x < mask->w; x++) {
            int dx = ox + x;
            if (dx < 0 || dx >= dst->w) continue;
            int sa = (int)(mp[y * mpitch + x] >> 24);
            if (sa == 0) continue;
            Uint32 d = dp[dy * dpitch + dx];
            int dr = (int)(d & 0xFF);
            int dg = (int)((d >> 8) & 0xFF);
            int db = (int)((d >> 16) & 0xFF);
            int da = (int)((d >> 24) & 0xFF);
            int oa = sa + da * (255 - sa) / 255;
            int den = oa * 255;
            if (den == 0) den = 1;
            int r = (col.r * sa * 255 + dr * da * (255 - sa)) / den;
            int g = (col.g * sa * 255 + dg * da * (255 - sa)) / den;
            int b = (col.b * sa * 255 + db * da * (255 - sa)) / den;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            dp[dy * dpitch + dx] = (Uint32)r | ((Uint32)g << 8) |
                                   ((Uint32)b << 16) | ((Uint32)oa << 24);
        }
    }
}

static SDL_Texture *build_piece_texture(App *a, TTF_Font *font, int glyph,
                                        SDL_Color fill, SDL_Color edge) {
    SDL_Color white = {255, 255, 255, 255};
    SDL_Surface *raw = TTF_RenderGlyph_Blended(font, (Uint16)glyph, white);
    if (!raw) return NULL;
    SDL_Surface *mask = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_RGBA32, 0);
    SDL_FreeSurface(raw);
    if (!mask) return NULL;

    SDL_Surface *dst = SDL_CreateRGBSurfaceWithFormat(0, GUI_SQ, GUI_SQ, 32,
                                                      SDL_PIXELFORMAT_RGBA32);
    if (!dst) {
        SDL_FreeSurface(mask);
        return NULL;
    }
    SDL_FillRect(dst, NULL, 0);
    int ox = (GUI_SQ - mask->w) / 2;
    int oy = (GUI_SQ - mask->h) / 2;
    /* Soft dark/light rim: offsets within radius ~2.2 px. */
    static const int offs[][2] = {
        {-2, 0}, {2, 0}, {0, -2}, {0, 2},
        {-1, -1}, {1, -1}, {-1, 1}, {1, 1},
        {-2, -1}, {2, -1}, {-2, 1}, {2, 1},
        {-1, -2}, {1, -2}, {-1, 2}, {1, 2},
    };
    for (size_t i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
        composite_mask(dst, mask, ox + offs[i][0], oy + offs[i][1], edge);
    }
    composite_mask(dst, mask, ox, oy, fill);
    SDL_Texture *tex = SDL_CreateTextureFromSurface(a->ren, dst);
    SDL_FreeSurface(dst);
    SDL_FreeSurface(mask);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    }
    return tex;
}

static const char *const PIECE_SPRITE_FILES[12] = {
    "wP.png", "wN.png", "wB.png", "wR.png", "wQ.png", "wK.png",
    "bP.png", "bN.png", "bB.png", "bR.png", "bQ.png", "bK.png"
};

static bool load_piece_sprites(App *a, const char *dir) {
    SDL_Texture *loaded[12] = {0};
    char path[2000];
    for (int p = 0; p < 12; p++) {
        int n = snprintf(path, sizeof(path), "%s/%s", dir, PIECE_SPRITE_FILES[p]);
        if (n < 0 || (size_t)n >= sizeof(path)) goto fail;
        SDL_Surface *surf = IMG_Load(path);
        if (!surf) goto fail;
        SDL_Texture *tex = SDL_CreateTextureFromSurface(a->ren, surf);
        SDL_FreeSurface(surf);
        if (!tex) goto fail;
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
        loaded[p] = tex;
    }
    for (int p = 0; p < 12; p++) a->pieces[p] = loaded[p];
    snprintf(a->assets_dir, sizeof(a->assets_dir), "%s", dir);
    a->pieces_from_sprites = true;
    return true;
fail:
    for (int p = 0; p < 12; p++) {
        if (loaded[p]) SDL_DestroyTexture(loaded[p]);
    }
    return false;
}

static bool pieces_dir_from_exe(char *out, size_t outsz) {
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0 || (size_t)n >= sizeof(exe)) return false;
    exe[n] = '\0';
    char *slash = strrchr(exe, '/');
    if (!slash) return false;
    if (slash == exe) slash[1] = '\0';
    else *slash = '\0';
    int w = snprintf(out, outsz, "%s/assets/pieces", exe);
    return w > 0 && (size_t)w < outsz;
}

static bool load_piece_sprites_auto(App *a) {
    const char *explicit_dir = a->assets_arg;
    if (!explicit_dir || !*explicit_dir) {
        const char *env = getenv("MINI_CHESS_ASSETS");
        if (env && *env) explicit_dir = env;
    }
    if (explicit_dir && *explicit_dir) {
        if (load_piece_sprites(a, explicit_dir)) return true;
        fprintf(stderr,
                "mini-chess-gui: warning: could not load piece sprites from '%s'; "
                "falling back to Unicode chess glyphs\n", explicit_dir);
        return false;
    }
    char cand[1600];
    if (pieces_dir_from_exe(cand, sizeof(cand)) && load_piece_sprites(a, cand)) return true;
    char cwd[1024];
    if (getcwd(cwd, sizeof(cwd))) {
        int w = snprintf(cand, sizeof(cand), "%s/assets/pieces", cwd);
        if (w > 0 && (size_t)w < sizeof(cand) && load_piece_sprites(a, cand)) return true;
    }
#ifdef MC_PIECES_DIR
    if (load_piece_sprites(a, MC_PIECES_DIR)) return true;
#endif
    fprintf(stderr,
            "mini-chess-gui: warning: piece sprites not found next to the executable, "
            "in ./assets/pieces or in the build-time source tree; "
            "falling back to Unicode chess glyphs\n");
    return false;
}

static bool build_piece_textures(App *a) {
    if (a->img_png && load_piece_sprites_auto(a)) return true;
    if (!a->img_png) {
        fprintf(stderr,
                "mini-chess-gui: warning: SDL2_image PNG support is unavailable (%s); "
                "falling back to Unicode chess glyphs\n", IMG_GetError());
    }

    /* Choose the largest font size whose tallest chess glyph fits the square. */
    int chosen = 0;
    SDL_Color white = {255, 255, 255, 255};
    for (int sz = GUI_SQ - 4; sz >= 24; sz -= 2) {
        TTF_Font *f = TTF_OpenFont(a->font_path, sz);
        if (!f) break;
        int maxdim = 0;
        for (int g = 0; g < 6; g++) {
            SDL_Surface *s = TTF_RenderGlyph_Blended(f, (Uint16)(0x265A + g), white);
            if (!s) continue;
            if (s->w > maxdim) maxdim = s->w;
            if (s->h > maxdim) maxdim = s->h;
            SDL_FreeSurface(s);
        }
        TTF_CloseFont(f);
        if (maxdim > 0 && maxdim <= GUI_SQ - 8) {
            chosen = sz;
            break;
        }
    }
    if (chosen == 0) chosen = 64;
    a->piece_font_size = chosen;
    TTF_Font *pf = get_font(a, chosen, false);
    if (!pf) return false;

    SDL_Color white_fill = {250, 247, 240, 255};
    SDL_Color white_edge = {43, 33, 28, 255};
    SDL_Color black_fill = {35, 32, 38, 255};
    SDL_Color black_edge = {238, 232, 220, 255};
    for (int p = 0; p < 12; p++) {
        int type = piece_type(p);
        int glyph = 0x265A + (KING - type);
        SDL_Color fill = piece_color(p) == WHITE ? white_fill : black_fill;
        SDL_Color edge = piece_color(p) == WHITE ? white_edge : black_edge;
        a->pieces[p] = build_piece_texture(a, pf, glyph, fill, edge);
        if (!a->pieces[p]) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Engine handling                                                     */
/* ------------------------------------------------------------------ */

static void app_set_engine_error(App *a, const char *detail, bool timeout) {
    gui_game_set_engine_error(&a->g, detail, timeout);
    a->barrier = false;
    a->newgame_on_barrier = false;
}

static void app_handle_engine_line(App *a, const char *line) {
    if (strncmp(line, "info", 4) == 0 && (line[4] == ' ' || line[4] == '\0')) {
        gui_game_parse_info(&a->g, line);
        return;
    }
    if (strcmp(line, "readyok") == 0) {
        if (a->barrier) {
            a->barrier = false;
            if (a->newgame_on_barrier) {
                a->newgame_on_barrier = false;
                if (a->engine_live && !gui_engine_send(&a->eng, "ucinewgame")) {
                    app_set_engine_error(a, "could not send ucinewgame to engine", false);
                }
            }
        }
        return;
    }
    char tok[8];
    if (gui_parse_bestmove_line(line, tok)) {
        if (a->barrier) return; /* stale bestmove from a cancelled search */
        if (!a->g.thinking) return;
        a->g.thinking = false;
        if (strcmp(tok, "0000") == 0) {
            gui_game_refresh_result(&a->g);
            if (a->g.result == GUI_RESULT_ONGOING) {
                app_set_engine_error(a, "engine reported no move in a playable position", false);
            }
            return;
        }
        Move m = parse_uci_move(&a->g.pos, tok);
        if (m == MOVE_NONE) {
            char msg[160];
            snprintf(msg, sizeof(msg), "engine returned illegal move '%s'", tok);
            app_set_engine_error(a, msg, false);
            return;
        }
        if (!gui_game_apply_move(&a->g, m)) {
            app_set_engine_error(a, "engine move could not be applied", false);
        }
        return;
    }
    /* "info string ..." and other diagnostic lines are ignored. */
}

static void engine_line_cb(const char *line, void *ud) {
    App *a = (App *)ud;
    app_handle_engine_line(a, line);
}

static void app_poll_engine(App *a) {
    if (a->eng.out_fd < 0 && a->eng.pid <= 0) return;
    bool was_live = a->engine_live;
    gui_engine_poll(&a->eng, engine_line_cb, a);
    if (was_live && !a->eng.alive) {
        char ex[96];
        char detail[200];
        a->engine_live = false;
        gui_engine_shutdown(&a->eng, 50);
        gui_engine_exit_text(&a->eng, ex, sizeof(ex));
        snprintf(detail, sizeof(detail), "engine stopped unexpectedly: %s", ex);
        app_set_engine_error(a, detail, false);
    }
}

static bool app_start_engine(App *a, char *err, size_t errsz) {
    gui_engine_shutdown(&a->eng, 100);
    a->engine_live = false;
    if (!gui_engine_start(&a->eng, a->has_engine_arg ? a->engine_arg : NULL,
                          err, errsz)) {
        return false;
    }
    if (!gui_engine_handshake(&a->eng, 5000, err, errsz)) {
        gui_engine_shutdown(&a->eng, 300);
        return false;
    }
    a->engine_live = true;
    a->barrier = false;
    a->newgame_on_barrier = false;
    return true;
}

static bool app_cancel_search(App *a) {
    if (!a->engine_live) {
        a->g.thinking = false;
        a->barrier = false;
        return true;
    }
    if (a->barrier) {
        a->g.thinking = false;
        return true;
    }
    if (!a->g.thinking) return true;
    bool ok = gui_engine_send(&a->eng, "stop");
    if (ok) ok = gui_engine_send(&a->eng, "isready");
    a->g.thinking = false;
    if (ok) {
        a->barrier = true;
        return true;
    }
    return false;
}

static void app_maybe_start_search(App *a) {
    if (a->quit || !a->engine_live || a->barrier) return;
    if (a->g.thinking || a->g.promo_active) return;
    if (a->g.result != GUI_RESULT_ONGOING) return;
    if (a->g.pos.side == a->g.human_color) return;
    if (a->g.engine_error[0]) return;
    if (!a->eng.alive) return;

    char *buf = a->cmdbuf;
    size_t cap = a->cmdbuf_cap;
    int len;
    if (a->g.cfg_startpos) {
        len = snprintf(buf, cap, "position startpos");
    } else {
        len = snprintf(buf, cap, "position fen %s", a->g.cfg_fen);
    }
    if (len < 0 || (size_t)len >= cap) return;
    if (a->g.move_count > 0) {
        len += snprintf(buf + len, cap - (size_t)len, " moves");
        for (int i = 0; i < a->g.move_count; i++) {
            int w = snprintf(buf + len, cap - (size_t)len, " %s", a->g.moves_uci[i]);
            if (w < 0 || (size_t)w >= cap - (size_t)len) break;
            len += w;
        }
    }
    char go[64];
    snprintf(go, sizeof(go), "go movetime %d", a->movetime_ms);
    if (!gui_engine_send(&a->eng, buf) || !gui_engine_send(&a->eng, go)) {
        gui_engine_shutdown(&a->eng, 50);
        a->engine_live = false;
        app_set_engine_error(a, "could not send a command to the engine", false);
        return;
    }
    a->g.thinking = true;
    a->thinking_since_ms = now_ms();
}

static void app_check_watchdog(App *a) {
    if (!a->g.thinking || !a->engine_live) return;
    int64_t limit = (int64_t)a->movetime_ms * 2 + 3000;
    if (now_ms() - a->thinking_since_ms > limit) {
        gui_engine_kill(&a->eng);
        a->engine_live = false;
        a->barrier = false;
        a->newgame_on_barrier = false;
        app_set_engine_error(a, "engine timed out and was terminated", true);
    }
}

/* ------------------------------------------------------------------ */
/* Game actions                                                        */
/* ------------------------------------------------------------------ */

static void app_new_game(App *a, int color) {
    app_cancel_search(a);
    if ((color == WHITE || color == BLACK) && color != a->g.human_color) {
        gui_game_set_human_color(&a->g, color);
    } else {
        gui_game_reset(&a->g);
    }
    gui_game_clear_engine_error(&a->g);
    a->g.thinking = false;
    a->history_scroll = 0;
    a->history_follow = true;
    a->last_seen_moves = 0;

    if (!a->engine_live) {
        char err[256] = "";
        if (app_start_engine(a, err, sizeof(err))) {
            a->engine_live = true;
        } else {
            app_set_engine_error(a, err, false);
            return;
        }
    } else {
        if (a->barrier) {
            a->newgame_on_barrier = true;
        } else if (!gui_engine_send(&a->eng, "ucinewgame")) {
            app_set_engine_error(a, "could not send ucinewgame to engine", false);
        }
    }
}

static void app_do_undo(App *a) {
    if (!gui_game_can_undo(&a->g)) return;
    app_cancel_search(a);
    if (!gui_game_undo(&a->g)) return;
    a->g.thinking = false;
    a->last_seen_moves = a->g.move_count;
}

static void app_do_flip(App *a) {
    gui_game_toggle_flip(&a->g);
}

static void app_adjust_time(App *a, int dir) {
    static const int presets[] = {100, 250, 500, 1000, 2000, 5000, 10000};
    int n = (int)(sizeof(presets) / sizeof(presets[0]));
    if (dir > 0) {
        for (int i = 0; i < n; i++) {
            if (presets[i] > a->movetime_ms) {
                a->movetime_ms = presets[i];
                return;
            }
        }
    } else if (dir < 0) {
        for (int i = n - 1; i >= 0; i--) {
            if (presets[i] < a->movetime_ms) {
                a->movetime_ms = presets[i];
                return;
            }
        }
    }
}

static bool app_point_clickable(App *a, int x, int y) {
    if (a->g.promo_active) return gui_hit_promo(&a->layout, x, y) >= 0;
    int btn = gui_hit_button(&a->layout, x, y);
    if (btn >= 0) {
        if (btn == GUI_BTN_UNDO && !gui_game_can_undo(&a->g)) return false;
        if (btn == GUI_BTN_WHITE && a->g.human_color == WHITE) return false;
        if (btn == GUI_BTN_BLACK && a->g.human_color == BLACK) return false;
        return true;
    }
    if (gui_game_human_can_move(&a->g)) {
        int sq = gui_pixel_to_square(&a->layout, a->g.flipped, x, y);
        if (sq < 0) return false;
        int p = a->g.pos.board[sq];
        if (p != EMPTY && piece_color(p) == a->g.human_color) return true;
        if (a->g.selected != NO_SQUARE) {
            for (int i = 0; i < a->g.selected_count; i++) {
                if (move_to(a->g.selected_moves[i]) == sq) return true;
            }
        }
    }
    return false;
}

static void app_update_cursor(App *a) {
    bool hand = app_point_clickable(a, a->mouse_x, a->mouse_y);
    if (hand != a->hand_cursor) {
        a->hand_cursor = hand;
        SDL_SetCursor(hand ? a->cursor_hand : a->cursor_arrow);
    }
}

static void app_handle_click(App *a, int x, int y) {
    if (a->g.promo_active) {
        int idx = gui_hit_promo(&a->layout, x, y);
        if (idx >= 0) {
            Move m;
            if (!gui_game_promotion_choose(&a->g, gui_promo_types[idx], &m)) {
                gui_game_promotion_cancel(&a->g);
            }
        } else {
            gui_game_promotion_cancel(&a->g);
        }
        return;
    }
    int btn = gui_hit_button(&a->layout, x, y);
    if (btn >= 0) {
        switch (btn) {
        case GUI_BTN_NEW: app_new_game(a, -1); break;
        case GUI_BTN_UNDO: app_do_undo(a); break;
        case GUI_BTN_FLIP: app_do_flip(a); break;
        case GUI_BTN_WHITE:
            if (a->g.human_color != WHITE) app_new_game(a, WHITE);
            break;
        case GUI_BTN_BLACK:
            if (a->g.human_color != BLACK) app_new_game(a, BLACK);
            break;
        case GUI_BTN_TIME_DEC: app_adjust_time(a, -1); break;
        case GUI_BTN_TIME_INC: app_adjust_time(a, +1); break;
        default: break;
        }
        return;
    }
    int sq = gui_pixel_to_square(&a->layout, a->g.flipped, x, y);
    if (sq >= 0) {
        Move m;
        (void)gui_game_click_square(&a->g, sq, &m);
    }
}

static int max_history_scroll(const App *a) {
    int rows = (a->g.move_count + 1) / 2;
    int max_scroll = rows - 9;
    if (max_scroll < 0) max_scroll = 0;
    return max_scroll;
}

static void app_handle_event(App *a, const SDL_Event *ev) {
    switch (ev->type) {
    case SDL_QUIT:
        a->quit = true;
        break;
    case SDL_KEYDOWN:
        if (ev->key.repeat) break;
        switch (ev->key.keysym.sym) {
        case SDLK_n:
            app_new_game(a, -1);
            break;
        case SDLK_u:
            app_do_undo(a);
            break;
        case SDLK_f:
            app_do_flip(a);
            break;
        case SDLK_ESCAPE:
            if (a->g.promo_active) gui_game_promotion_cancel(&a->g);
            else a->quit = true;
            break;
        case SDLK_q:
            a->quit = true;
            break;
        default:
            break;
        }
        break;
    case SDL_MOUSEMOTION:
        a->mouse_x = ev->motion.x;
        a->mouse_y = ev->motion.y;
        break;
    case SDL_MOUSEBUTTONDOWN:
        a->mouse_x = ev->button.x;
        a->mouse_y = ev->button.y;
        if (ev->button.button == SDL_BUTTON_LEFT) {
            app_handle_click(a, ev->button.x, ev->button.y);
        } else if (ev->button.button == SDL_BUTTON_X1) {
            app_do_flip(a);
        }
        break;
    case SDL_MOUSEWHEEL: {
        int mx = 0, my = 0;
        SDL_GetMouseState(&mx, &my);
        if (gui_rect_contains(&a->layout.history, mx, my)) {
            int delta = ev->wheel.y;
            int ms = max_history_scroll(a);
            a->history_scroll -= delta;
            if (a->history_scroll < 0) a->history_scroll = 0;
            if (a->history_scroll > ms) a->history_scroll = ms;
            a->history_follow = (a->history_scroll >= ms);
        }
        break;
    }
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* State text (state file, print_state, script assertions)             */
/* ------------------------------------------------------------------ */

static void appendf(char *buf, size_t cap, size_t *len, const char *fmt, ...) {
    if (*len >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (w < 0) return;
    if ((size_t)w >= cap - *len) {
        *len = cap - 1;
    } else {
        *len += (size_t)w;
    }
}

static void legal_csv(const GuiGame *g, char *out, size_t outsz) {
    out[0] = '\0';
    if (g->selected == NO_SQUARE || g->selected_count <= 0) {
        snprintf(out, outsz, "-");
        return;
    }
    char items[64][8];
    int n = 0;
    for (int i = 0; i < g->selected_count && n < 64; i++) {
        move_to_uci(g->selected_moves[i], items[n]);
        n++;
    }
    for (int i = 1; i < n; i++) {
        char key[8];
        snprintf(key, sizeof(key), "%s", items[i]);
        int j = i - 1;
        while (j >= 0 && strcmp(items[j], key) > 0) {
            memcpy(items[j + 1], items[j], sizeof(items[j]));
            j--;
        }
        memcpy(items[j + 1], key, sizeof(key));
    }
    size_t len = 0;
    for (int i = 0; i < n && len + 8 < outsz; i++) {
        int w = snprintf(out + len, outsz - len, "%s%s", i ? "," : "", items[i]);
        if (w < 0) break;
        len += (size_t)w;
    }
}

static void build_state_lines(const App *a, char *out, size_t cap) {
    size_t len = 0;
    out[0] = '\0';
    char fen[160];
    fen_generate(&a->g.pos, fen, sizeof(fen));
    appendf(out, cap, &len, "fen %s\n", fen);
    char moves[MAX_HISTORY * 6 + 8];
    moves[0] = '\0';
    size_t mlen = 0;
    for (int i = 0; i < a->g.move_count; i++) {
        int w = snprintf(moves + mlen, sizeof(moves) - mlen, "%s%s",
                         i ? " " : "", a->g.moves_uci[i]);
        if (w < 0 || (size_t)w >= sizeof(moves) - mlen) break;
        mlen += (size_t)w;
    }
    appendf(out, cap, &len, "moves %s\n", mlen ? moves : "-");
    appendf(out, cap, &len, "moves_count %d\n", a->g.move_count);
    char status[128];
    gui_game_status_text(&a->g, status, sizeof(status));
    appendf(out, cap, &len, "status %s\n", status);
    appendf(out, cap, &len, "result %s\n", gui_result_name(a->g.result));
    char sqbuf[3];
    appendf(out, cap, &len, "selected %s\n",
            a->g.selected == NO_SQUARE ? "none" : gui_square_name(a->g.selected, sqbuf));
    char legal[600];
    legal_csv(&a->g, legal, sizeof(legal));
    appendf(out, cap, &len, "legal %s\n", legal);
    appendf(out, cap, &len, "promo %d\n", a->g.promo_active ? 1 : 0);
    appendf(out, cap, &len, "human %s\n", a->g.human_color == WHITE ? "White" : "Black");
    appendf(out, cap, &len, "flip %d\n", a->g.flipped ? 1 : 0);
    appendf(out, cap, &len, "thinking %d\n", a->g.thinking ? 1 : 0);
    appendf(out, cap, &len, "engine_alive %d\n", a->engine_live ? 1 : 0);
    appendf(out, cap, &len, "engine_pid %ld\n", (long)a->eng.pid);
    appendf(out, cap, &len, "engine_name %s\n", a->eng.name[0] ? a->eng.name : "-");
    appendf(out, cap, &len, "error %s\n", a->g.engine_error[0] ? a->g.engine_error : "-");
    appendf(out, cap, &len, "error_timeout %d\n", a->g.engine_timeout ? 1 : 0);
    char info[256];
    gui_game_engine_info_text(&a->g, info, sizeof(info));
    appendf(out, cap, &len, "info %s\n", info);
    appendf(out, cap, &len, "movetime %d\n", a->movetime_ms);
}

static void app_sync_state_file(App *a) {
    if (!a->state_file) return;
    char buf[STATE_BUF_MAX];
    build_state_lines(a, buf, sizeof(buf));
    if (a->state_written_once && strcmp(buf, a->last_state) == 0) return;
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", a->state_file);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fputs(buf, f);
    fclose(f);
    if (rename(tmp, a->state_file) == 0) {
        snprintf(a->last_state, sizeof(a->last_state), "%s", buf);
        a->state_written_once = true;
    } else {
        remove(tmp);
    }
}

static void print_state(const App *a) {
    char buf[STATE_BUF_MAX];
    build_state_lines(a, buf, sizeof(buf));
    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        printf("STATE %s\n", p);
        if (!nl) break;
        p = nl + 1;
    }
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* Rendering                                                           */
/* ------------------------------------------------------------------ */

static bool square_is_light(int sq) {
    return ((file_of(sq) + rank_of(sq)) & 1) == 1;
}

static void format_movetime(int ms, char *out, size_t outsz) {
    if (ms >= 1000) snprintf(out, outsz, "%.1f s", (double)ms / 1000.0);
    else snprintf(out, outsz, "%d ms", ms);
}

static SDL_Color status_color(const GuiGame *g) {
    if (g->engine_error[0]) return COL_ERROR;
    if (g->thinking) return COL_THINK;
    if (g->result == GUI_RESULT_CHECKMATE) {
        return g->winner == g->human_color ? COL_WIN : COL_LOSE;
    }
    if (g->result != GUI_RESULT_ONGOING) return COL_DRAW;
    if (g->in_check) return COL_CHECK;
    return COL_TEXT;
}

static void draw_board(App *a) {
    const GuiLayout *l = &a->layout;
    const GuiGame *g = &a->g;

    /* Frame / shadow. */
    draw_round_rect(a, l->board.x - 5, l->board.y - 5,
                    l->board.w + 10, l->board.h + 10, 8, (SDL_Color){11, 14, 20, 255});
    draw_round_rect(a, l->board.x - 2, l->board.y - 2,
                    l->board.w + 4, l->board.h + 4, 5, COL_PANEL_LINE);

    /* Squares. */
    for (int sq = 0; sq < 64; sq++) {
        int x, y, w, h;
        gui_square_rect(l, sq, g->flipped, &x, &y, &w, &h);
        SDL_Color c = square_is_light(sq) ? COL_SQ_LIGHT : COL_SQ_DARK;
        SDL_SetRenderDrawColor(a->ren, c.r, c.g, c.b, 255);
        SDL_Rect r = {x, y, w, h};
        SDL_RenderFillRect(a->ren, &r);
    }

    /* Highlights. */
    SDL_BlendMode oldmode;
    SDL_GetRenderDrawBlendMode(a->ren, &oldmode);
    SDL_SetRenderDrawBlendMode(a->ren, SDL_BLENDMODE_BLEND);
    if (g->has_last) {
        SDL_Color hl = {246, 196, 83, 70};
        int sqs[2] = {g->last_from, g->last_to};
        for (int i = 0; i < 2; i++) {
            int x, y, w, h;
            gui_square_rect(l, sqs[i], g->flipped, &x, &y, &w, &h);
            SDL_SetRenderDrawColor(a->ren, hl.r, hl.g, hl.b, hl.a);
            SDL_Rect r = {x, y, w, h};
            SDL_RenderFillRect(a->ren, &r);
        }
    }
    if (g->selected != NO_SQUARE) {
        int x, y, w, h;
        gui_square_rect(l, g->selected, g->flipped, &x, &y, &w, &h);
        SDL_SetRenderDrawColor(a->ren, 246, 196, 83, 120);
        SDL_Rect r = {x, y, w, h};
        SDL_RenderFillRect(a->ren, &r);
    }
    if (g->in_check) {
        int ksq = g->pos.king_sq[g->pos.side];
        int x, y, w, h;
        gui_square_rect(l, ksq, g->flipped, &x, &y, &w, &h);
        SDL_SetRenderDrawColor(a->ren, 222, 66, 58, 135);
        SDL_Rect r = {x, y, w, h};
        SDL_RenderFillRect(a->ren, &r);
    }
    /* Hover hint on own pieces / legal destinations. */
    if (gui_game_human_can_move(g) && !g->promo_active) {
        int hsq = gui_pixel_to_square(l, g->flipped, a->mouse_x, a->mouse_y);
        if (hsq >= 0) {
            bool actionable = false;
            int p = g->pos.board[hsq];
            if (p != EMPTY && piece_color(p) == g->human_color) actionable = true;
            if (!actionable && g->selected != NO_SQUARE) {
                for (int i = 0; i < g->selected_count; i++) {
                    if (move_to(g->selected_moves[i]) == hsq) {
                        actionable = true;
                        break;
                    }
                }
            }
            if (actionable) {
                int x, y, w, h;
                gui_square_rect(l, hsq, g->flipped, &x, &y, &w, &h);
                SDL_SetRenderDrawColor(a->ren, 255, 255, 255, 34);
                SDL_Rect r = {x, y, w, h};
                SDL_RenderFillRect(a->ren, &r);
            }
        }
    }
    SDL_SetRenderDrawBlendMode(a->ren, oldmode);

    /* Coordinates. */
    for (int col = 0; col < 8; col++) {
        int file = g->flipped ? 7 - col : col;
        int rank_bottom = g->flipped ? 7 : 0;
        int sq = make_square(file, rank_bottom);
        int x, y, w, h;
        gui_square_rect(l, sq, g->flipped, &x, &y, &w, &h);
        char label[2] = {(char)('a' + file), '\0'};
        SDL_Color tc = square_is_light(sq) ? COL_COORD_LIGHT : COL_COORD_DARK;
        int tw = 0, th = 0;
        TTF_Font *f = get_font(a, 12, true);
        if (f) TTF_SizeUTF8(f, label, &tw, &th);
        draw_text(a, label, x + w - 6 - tw, y + h - 5 - th, 12, true, tc, 0, 0);
    }
    for (int row = 0; row < 8; row++) {
        int rank = g->flipped ? row : 7 - row;
        int file_left = g->flipped ? 7 : 0;
        int sq = make_square(file_left, rank);
        int x, y, w, h;
        gui_square_rect(l, sq, g->flipped, &x, &y, &w, &h);
        char label[2] = {(char)('1' + rank), '\0'};
        SDL_Color tc = square_is_light(sq) ? COL_COORD_LIGHT : COL_COORD_DARK;
        draw_text(a, label, x + 6, y + 4, 12, true, tc, 0, 0);
    }

    /* Legal move indicators: dots for quiet moves, rings for captures. */
    if (g->selected != NO_SQUARE && g->selected_count > 0) {
        bool seen[64];
        memset(seen, 0, sizeof(seen));
        for (int i = 0; i < g->selected_count; i++) {
            Move m = g->selected_moves[i];
            int to = move_to(m);
            if (seen[to]) continue;
            seen[to] = true;
            int x, y, w, h;
            gui_square_rect(l, to, g->flipped, &x, &y, &w, &h);
            int cx = x + w / 2, cy = y + h / 2;
            if (move_is_capture(&g->pos, m)) {
                draw_ring(a, cx, cy, 34, 5, COL_RING);
            } else {
                draw_circle(a, cx, cy, 10, COL_DOT);
            }
        }
    }

    /* Pieces. */
    for (int sq = 0; sq < 64; sq++) {
        int p = g->pos.board[sq];
        if (p == EMPTY) continue;
        int x, y, w, h;
        gui_square_rect(l, sq, g->flipped, &x, &y, &w, &h);
        if (a->pieces[p]) {
            SDL_Rect dst = {x, y, w, h};
            SDL_RenderCopy(a->ren, a->pieces[p], NULL, &dst);
        }
    }
}

static void draw_button(App *a, const GuiRect *r, const char *label, bool enabled,
                        bool active, bool hovered) {
    SDL_Color fill = COL_BTN, line = COL_BTN_LINE, text = COL_TEXT;
    if (active) {
        fill = hovered ? COL_ACCENT_HOVER : COL_ACCENT;
        line = COL_ACCENT_LINE;
        text = (SDL_Color){248, 250, 247, 255};
    } else if (!enabled) {
        fill = COL_BTN_OFF;
        line = COL_BTN_OFF_LINE;
        text = COL_BTN_OFF_TEXT;
    } else if (hovered) {
        fill = COL_BTN_HOVER;
        line = COL_BTN_LINE_HOVER;
    }
    draw_panel(a, r->x, r->y, r->w, r->h, 9, fill, line, 1);
    draw_text(a, label, r->x, r->y + (r->h - 19) / 2, 14, true, text, 1, r->w);
}

static void draw_sidebar(App *a) {
    const GuiLayout *l = &a->layout;
    const GuiGame *g = &a->g;
    int mx = a->mouse_x, my = a->mouse_y;

    /* Title block. */
    draw_text(a, "mini-chess", 732, 24, 34, true, COL_TEXT, 0, 0);
    draw_text(a, "play chess against the engine", 734, 72, 13, false, COL_TEXT_DIM, 0, 0);
    draw_round_rect(a, 732, 94, 44, 3, 1, COL_ACCENT);

    /* Status card. */
    draw_panel(a, l->status_card.x, l->status_card.y, l->status_card.w,
               l->status_card.h, 12, COL_PANEL, COL_PANEL_LINE, 1);
    draw_text(a, "STATUS", 752, 112, 11, true, COL_TEXT_FAINT, 0, 0);
    char status[128];
    gui_game_status_text(g, status, sizeof(status));
    draw_text(a, status, 752, 130, 21, true, status_color(g), 0, 320);
    char turn[96];
    gui_game_turn_text(g, turn, sizeof(turn));
    int dotcx = 758, dotcy = 183;
    if (g->result != GUI_RESULT_ONGOING) {
        draw_circle(a, dotcx, dotcy, 5, (SDL_Color){120, 128, 146, 255});
        draw_circle(a, dotcx, dotcy, 3, COL_DRAW);
    } else {
        draw_circle(a, dotcx, dotcy, 5, (SDL_Color){120, 128, 146, 255});
        SDL_Color sidec = g->pos.side == WHITE ? (SDL_Color){246, 240, 228, 255}
                                               : (SDL_Color){28, 30, 38, 255};
        draw_circle(a, dotcx, dotcy, 3, sidec);
    }
    draw_text(a, turn, 772, 174, 14, false, (SDL_Color){200, 208, 222, 255}, 0, 300);

    /* Engine info strip. */
    draw_panel(a, l->engine_strip.x, l->engine_strip.y, l->engine_strip.w,
               l->engine_strip.h, 9, COL_CARD, COL_CARD_LINE, 1);
    SDL_Color dotc = (SDL_Color){100, 112, 132, 255};
    if (g->engine_error[0]) {
        dotc = COL_ERROR;
    } else if (g->thinking) {
        double phase = (double)(now_ms() % 1000) / 1000.0;
        Uint8 alpha = (Uint8)(150 + 105 * (0.5 + 0.5 * sin(phase * 6.283185307179586)));
        dotc = with_alpha(COL_ACCENT_LINE, alpha);
    } else if (g->info.valid) {
        dotc = COL_ACCENT_LINE;
    }
    draw_circle(a, 748, 233, 4, dotc);
    char info[256];
    gui_game_engine_info_text(g, info, sizeof(info));
    SDL_Color ic = g->engine_error[0] ? COL_ERROR : (SDL_Color){160, 171, 191, 255};
    draw_text(a, info, 760, 225, 13, false, ic, 0, 320);

    /* Control buttons row 1. */
    bool can_undo = gui_game_can_undo(g);
    draw_button(a, &l->new_game, "New Game", true, false,
                gui_rect_contains(&l->new_game, mx, my));
    draw_button(a, &l->undo, "Undo", can_undo, false,
                can_undo && gui_rect_contains(&l->undo, mx, my));
    draw_button(a, &l->flip, "Flip Board", true, false,
                gui_rect_contains(&l->flip, mx, my));

    /* Play as White / Black. */
    draw_text(a, "Play as", 732, 319, 13, false, COL_TEXT_DIM, 0, 0);
    draw_button(a, &l->play_white, "White", true, g->human_color == WHITE,
                gui_rect_contains(&l->play_white, mx, my));
    draw_button(a, &l->play_black, "Black", true, g->human_color == BLACK,
                gui_rect_contains(&l->play_black, mx, my));

    /* Engine time selector. */
    draw_text(a, "Engine time", 732, 365, 13, false, COL_TEXT_DIM, 0, 0);
    draw_button(a, &l->time_dec, "−", a->movetime_ms > 100, false,
                a->movetime_ms > 100 && gui_rect_contains(&l->time_dec, mx, my));
    draw_button(a, &l->time_inc, "+", a->movetime_ms < 10000, false,
                a->movetime_ms < 10000 && gui_rect_contains(&l->time_inc, mx, my));
    draw_panel(a, l->time_value.x, l->time_value.y, l->time_value.w,
               l->time_value.h, 9, COL_CARD, COL_CARD_LINE, 1);
    char tbuf[32];
    format_movetime(a->movetime_ms, tbuf, sizeof(tbuf));
    draw_text(a, tbuf, l->time_value.x, l->time_value.y + 8, 14, true,
              COL_TEXT, 1, l->time_value.w);

    /* Move history card. */
    draw_panel(a, l->history.x, l->history.y, l->history.w, l->history.h,
               12, COL_CARD, COL_CARD_LINE, 1);
    draw_text(a, "Moves", 752, 416, 16, true, COL_TEXT, 0, 0);
    if (g->result != GUI_RESULT_ONGOING) {
        const char *tag = "½-½";
        if (g->result == GUI_RESULT_CHECKMATE) tag = g->winner == WHITE ? "1-0" : "0-1";
        draw_text_box_right(a, tag, 1076, 418, 14, true, COL_AMBER);
    }
    draw_text(a, "#", 752, 444, 11, true, COL_TEXT_FAINT, 0, 0);
    draw_text(a, "White", 800, 444, 11, true, COL_TEXT_FAINT, 0, 0);
    draw_text(a, "Black", 944, 444, 11, true, COL_TEXT_FAINT, 0, 0);
    SDL_SetRenderDrawColor(a->ren, 37, 45, 60, 255);
    SDL_Rect sep = {748, 464, 328, 1};
    SDL_RenderFillRect(a->ren, &sep);

    int rows = (g->move_count + 1) / 2;
    int max_scroll = max_history_scroll(a);
    if (a->history_follow) a->history_scroll = max_scroll;
    if (a->history_scroll < 0) a->history_scroll = 0;
    if (a->history_scroll > max_scroll) a->history_scroll = max_scroll;
    int y0 = 470, row_h = 27, visible = 9;
    int latest = g->move_count - 1;
    for (int r = a->history_scroll; r < rows && r < a->history_scroll + visible; r++) {
        int y = y0 + (r - a->history_scroll) * row_h;
        int wi = r * 2;
        int bi = r * 2 + 1;
        bool row_has_latest = (wi == latest) || (bi == latest);
        if (row_has_latest) {
            draw_round_rect(a, 744, y - 2, 336, 25, 6, (SDL_Color){40, 48, 64, 255});
        }
        char num[16];
        snprintf(num, sizeof(num), "%d.", r + 1);
        draw_text(a, num, 752, y + 4, 13, false, COL_TEXT_FAINT, 0, 0);
        if (wi < g->move_count) {
            bool hot = (wi == latest);
            draw_text(a, g->moves_san[wi], 800, y + 1, 16, hot, hot ? COL_AMBER : COL_TEXT, 0, 0);
        }
        if (bi < g->move_count) {
            bool hot = (bi == latest);
            draw_text(a, g->moves_san[bi], 944, y + 1, 16, hot, hot ? COL_AMBER : COL_TEXT, 0, 0);
        }
    }
    if (rows == 0) {
        draw_text(a, "No moves yet — click a piece to begin.", 752, 482, 13, false,
                  COL_TEXT_FAINT, 0, 310);
    }
    if (max_scroll > 0) {
        int track_x = 1084, track_y = 470, track_h = 238;
        draw_round_rect(a, track_x, track_y, 4, track_h, 2, (SDL_Color){32, 39, 52, 255});
        int thumb_h = track_h * visible / rows;
        if (thumb_h < 24) thumb_h = 24;
        int thumb_y = track_y + (track_h - thumb_h) * a->history_scroll / max_scroll;
        draw_round_rect(a, track_x, thumb_y, 4, thumb_h, 2, (SDL_Color){97, 112, 138, 255});
    }
}

static void draw_promo_overlay(App *a) {
    const GuiGame *g = &a->g;
    SDL_SetRenderDrawBlendMode(a->ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(a->ren, 6, 8, 12, 170);
    SDL_Rect full = {0, 0, GUI_WINDOW_W, GUI_WINDOW_H};
    SDL_RenderFillRect(a->ren, &full);

    GuiRect choices[4], card;
    gui_promo_layout(&a->layout, choices, &card);
    draw_round_rect(a, card.x - 3, card.y - 3, card.w + 6, card.h + 6, 15, (SDL_Color){10, 13, 19, 255});
    draw_panel(a, card.x, card.y, card.w, card.h, 13, COL_PANEL, COL_PANEL_LINE, 1);
    draw_text(a, "Promote to", card.x + 26, card.y + 18, 17, true, COL_TEXT, 0, 0);
    draw_text_box_right(a, "click outside to cancel", card.x + card.w - 26,
                        card.y + 22, 11, false, COL_TEXT_FAINT);
    for (int i = 0; i < 4; i++) {
        const GuiRect *r = &choices[i];
        bool hov = gui_rect_contains(r, a->mouse_x, a->mouse_y);
        draw_panel(a, r->x, r->y, r->w, r->h, 10,
                   hov ? COL_BTN_HOVER : COL_BTN,
                   hov ? COL_AMBER : COL_BTN_LINE, 1);
        int p = make_piece(g->human_color, gui_promo_types[i]);
        if (a->pieces[p]) {
            SDL_Rect dst = {r->x + 2, r->y + 2, r->w - 4, r->h - 4};
            SDL_RenderCopy(a->ren, a->pieces[p], NULL, &dst);
        }
    }
}

static void app_draw_frame(App *a) {
    SDL_SetRenderDrawColor(a->ren, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(a->ren);
    draw_board(a);
    draw_sidebar(a);
    if (a->g.promo_active) draw_promo_overlay(a);
}

/* ------------------------------------------------------------------ */
/* Screenshots                                                         */
/* ------------------------------------------------------------------ */

static bool write_ppm(const char *path, const Uint32 *pixels, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    unsigned char *row = malloc((size_t)w * 3);
    if (!row) {
        fclose(f);
        return false;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            Uint32 p = pixels[y * w + x];
            row[x * 3 + 0] = (unsigned char)(p & 0xFF);
            row[x * 3 + 1] = (unsigned char)((p >> 8) & 0xFF);
            row[x * 3 + 2] = (unsigned char)((p >> 16) & 0xFF);
        }
        if (fwrite(row, 3, (size_t)w, f) != (size_t)w) {
            free(row);
            fclose(f);
            return false;
        }
    }
    free(row);
    fclose(f);
    return true;
}

static bool has_suffix_ci(const char *s, const char *suffix) {
    size_t ls = strlen(s), lf = strlen(suffix);
    if (ls < lf) return false;
    return strcasecmp(s + ls - lf, suffix) == 0;
}

static bool convert_ppm_to_png(const char *ppm, const char *png) {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execlp("magick", "magick", ppm, "-strip", png, (char *)NULL);
        execlp("convert", "convert", ppm, "-strip", png, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool app_capture_screenshot(App *a, const char *path) {
    app_draw_frame(a);
    int ow = 0, oh = 0;
    if (SDL_GetRendererOutputSize(a->ren, &ow, &oh) != 0 || ow <= 0 || oh <= 0) {
        fprintf(stderr, "mini-chess-gui: cannot determine framebuffer size: %s\n",
                SDL_GetError());
        return false;
    }
    size_t npix = (size_t)ow * (size_t)oh;
    Uint32 *pixels = malloc(npix * sizeof(Uint32));
    if (!pixels) {
        fprintf(stderr, "mini-chess-gui: out of memory reading framebuffer\n");
        return false;
    }
    if (SDL_RenderReadPixels(a->ren, NULL, SDL_PIXELFORMAT_RGBA32, pixels, ow * 4) != 0) {
        fprintf(stderr, "mini-chess-gui: SDL_RenderReadPixels failed: %s\n", SDL_GetError());
        free(pixels);
        return false;
    }
    SDL_RenderPresent(a->ren);

    bool ok = false;
    if (has_suffix_ci(path, ".ppm")) {
        ok = write_ppm(path, pixels, ow, oh);
        if (!ok) fprintf(stderr, "mini-chess-gui: could not write '%s'\n", path);
    } else {
        char tmp[1100];
        snprintf(tmp, sizeof(tmp), "%s.tmp.ppm", path);
        if (!write_ppm(tmp, pixels, ow, oh)) {
            fprintf(stderr, "mini-chess-gui: could not write temporary '%s'\n", tmp);
        } else if (!convert_ppm_to_png(tmp, path)) {
            fprintf(stderr,
                    "mini-chess-gui: PNG conversion failed (is ImageMagick installed?); "
                    "wrote raw PPM instead\n");
            char fallback[1200];
            snprintf(fallback, sizeof(fallback), "%s.ppm", path);
            if (rename(tmp, fallback) == 0) {
                fprintf(stderr, "mini-chess-gui: screenshot saved to %s\n", fallback);
            }
            ok = false;
        } else {
            remove(tmp);
            ok = true;
        }
    }
    free(pixels);
    if (ok) printf("mini-chess-gui: screenshot saved to %s (%dx%d)\n", path, ow, oh);
    fflush(stdout);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Tick and cursor state                                               */
/* ------------------------------------------------------------------ */

static void app_tick(App *a) {
    app_poll_engine(a);
    if (!a->quit) app_check_watchdog(a);
    if (!a->quit) app_maybe_start_search(a);
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        app_handle_event(a, &ev);
        if (a->quit) break;
    }
    if (!a->quit) app_maybe_start_search(a);
    app_update_cursor(a);
    app_sync_state_file(a);

    /* Auto-follow new moves in the history view. */
    if (a->g.move_count > a->last_seen_moves) a->history_follow = true;
    a->last_seen_moves = a->g.move_count;
}

static bool app_engine_idle(const App *a) {
    if (a->g.thinking || a->barrier) return false;
    if (a->g.result != GUI_RESULT_ONGOING) return true;
    if (a->g.pos.side == a->g.human_color) return true;
    if (a->g.engine_error[0] || !a->engine_live) return true;
    return false;
}

/* Pumps the app until the engine is idle or timeout expires. */
static bool app_wait_idle(App *a, int timeout_ms) {
    int64_t deadline = now_ms() + timeout_ms;
    while (!a->quit && !g_signal_quit) {
        app_tick(a);
        if (app_engine_idle(a)) return true;
        if (now_ms() >= deadline) return false;
        sleep_ms(2);
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Script mode (headless tests)                                        */
/* ------------------------------------------------------------------ */

static void push_click(App *a, int x, int y) {
    (void)a;
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEMOTION;
    ev.motion.type = SDL_MOUSEMOTION;
    ev.motion.x = x;
    ev.motion.y = y;
    ev.motion.xrel = 0;
    ev.motion.yrel = 0;
    ev.motion.state = 0;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.type = SDL_MOUSEBUTTONDOWN;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_PRESSED;
    ev.button.clicks = 1;
    ev.button.x = x;
    ev.button.y = y;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.type = SDL_MOUSEBUTTONUP;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_RELEASED;
    ev.button.clicks = 1;
    ev.button.x = x;
    ev.button.y = y;
    SDL_PushEvent(&ev);
}

static void push_key(App *a, SDL_Keycode sym) {
    (void)a;
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN;
    ev.key.type = SDL_KEYDOWN;
    ev.key.state = SDL_PRESSED;
    ev.key.repeat = 0;
    ev.key.keysym.sym = sym;
    SDL_PushEvent(&ev);
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYUP;
    ev.key.type = SDL_KEYUP;
    ev.key.state = SDL_RELEASED;
    ev.key.keysym.sym = sym;
    SDL_PushEvent(&ev);
}

static int parse_square_arg(const char *s) {
    if (!s || strlen(s) < 2) return NO_SQUARE;
    int f = tolower((unsigned char)s[0]) - 'a';
    int r = s[1] - '1';
    if (!on_board(f, r)) return NO_SQUARE;
    return make_square(f, r);
}

static void script_fail(Script *s, App *a, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    fprintf(stderr, "SCRIPT ERROR (%s:%d): %s\n",
            s->name ? s->name : "script", s->current_line, msg);
    fflush(stderr);
    s->failed = true;
    a->exit_code = 1;
    a->quit = true;
}

static bool script_arg_int(const char *rest, int *out, const char **tail) {
    char *end = NULL;
    errno = 0;
    long v = strtol(rest, &end, 10);
    if (end == rest || errno != 0) return false;
    *out = (int)v;
    if (tail) {
        while (*end && isspace((unsigned char)*end)) end++;
        *tail = end;
    }
    return true;
}

/* Executes script commands until one has to wait or yields to the event
 * loop (synthesized clicks/keys). */
static void script_step(App *a, Script *s) {
    if (s->finished || s->failed) return;
    int64_t now = now_ms();
    if (s->wait_kind != WAIT_NONE) {
        bool done = false;
        switch (s->wait_kind) {
        case WAIT_IDLE:
            done = app_engine_idle(a);
            break;
        case WAIT_MS:
            done = now >= s->wait_deadline;
            break;
        case WAIT_MOVES:
            done = a->g.move_count >= s->wait_arg;
            break;
        case WAIT_STATUS: {
            char status[128];
            gui_game_status_text(&a->g, status, sizeof(status));
            done = strstr(status, s->wait_substr) != NULL;
            break;
        }
        default:
            done = true;
            break;
        }
        if (done) {
            s->wait_kind = WAIT_NONE;
        } else if (now >= s->wait_deadline) {
            s->current_line = s->wait_line;
            script_fail(s, a, "timeout waiting for condition");
            return;
        } else {
            return;
        }
    }

    while (!s->finished && !s->failed && !a->quit) {
        if (s->next >= s->nlines) {
            s->finished = true;
            return;
        }
        int line_no = s->next + 1;
        s->current_line = line_no;
        const char *raw = s->lines[s->next++];
        char line[1024];
        snprintf(line, sizeof(line), "%s", raw);
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        size_t plen = strlen(p);
        while (plen > 0 && isspace((unsigned char)p[plen - 1])) p[--plen] = '\0';
        if (*p == '\0' || *p == '#') continue;

        char *cmd = p;
        char *rest = p;
        while (*rest && !isspace((unsigned char)*rest)) rest++;
        if (*rest) {
            *rest++ = '\0';
            while (*rest && isspace((unsigned char)*rest)) rest++;
        }

        if (strcmp(cmd, "wait_idle") == 0) {
            int t = 15000;
            if (*rest && !script_arg_int(rest, &t, NULL)) {
                script_fail(s, a, "wait_idle expects milliseconds");
                return;
            }
            if (app_engine_idle(a)) continue;
            s->wait_kind = WAIT_IDLE;
            s->wait_line = line_no;
            s->wait_deadline = now_ms() + (t > 0 ? t : 15000);
            return;
        } else if (strcmp(cmd, "wait_ms") == 0 || strcmp(cmd, "sleep") == 0) {
            int t = 0;
            if (!script_arg_int(rest, &t, NULL) || t < 0) {
                script_fail(s, a, "wait_ms expects non-negative milliseconds");
                return;
            }
            if (t == 0) continue;
            s->wait_kind = WAIT_MS;
            s->wait_line = line_no;
            s->wait_deadline = now_ms() + t;
            return;
        } else if (strcmp(cmd, "wait_moves") == 0) {
            int n = 0, t = 15000;
            const char *tail = rest;
            if (!script_arg_int(tail, &n, &tail) || n < 0) {
                script_fail(s, a, "wait_moves expects a count");
                return;
            }
            if (*tail && (!script_arg_int(tail, &t, NULL) || t <= 0)) {
                script_fail(s, a, "wait_moves timeout must be positive");
                return;
            }
            if (a->g.move_count >= n) continue;
            s->wait_kind = WAIT_MOVES;
            s->wait_arg = n;
            s->wait_line = line_no;
            s->wait_deadline = now_ms() + (t > 0 ? t : 15000);
            return;
        } else if (strcmp(cmd, "wait_status") == 0) {
            int t = 0;
            const char *tail = rest;
            if (!script_arg_int(tail, &t, &tail) || t <= 0) {
                script_fail(s, a, "wait_status expects <timeout_ms> <text>");
                return;
            }
            char status[128];
            gui_game_status_text(&a->g, status, sizeof(status));
            if (*tail && strstr(status, tail)) continue;
            s->wait_kind = WAIT_STATUS;
            s->wait_line = line_no;
            snprintf(s->wait_substr, sizeof(s->wait_substr), "%s", tail);
            s->wait_deadline = now_ms() + t;
            return;
        } else if (strcmp(cmd, "expect_status") == 0) {
            char status[128];
            gui_game_status_text(&a->g, status, sizeof(status));
            if (strstr(status, rest) == NULL) {
                script_fail(s, a, "status is \"%s\", expected to contain \"%s\"", status, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_fen") == 0) {
            char fen[160];
            fen_generate(&a->g.pos, fen, sizeof(fen));
            if (strcmp(fen, rest) != 0) {
                script_fail(s, a, "FEN is \"%s\", expected \"%s\"", fen, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_moves") == 0) {
            char moves[MAX_HISTORY * 6 + 8];
            size_t mlen = 0;
            moves[0] = '\0';
            for (int i = 0; i < a->g.move_count; i++) {
                int w = snprintf(moves + mlen, sizeof(moves) - mlen, "%s%s",
                                 i ? " " : "", a->g.moves_uci[i]);
                if (w < 0 || (size_t)w >= sizeof(moves) - mlen) break;
                mlen += (size_t)w;
            }
            if ((strcmp(rest, "-") == 0 && mlen == 0) || strcmp(moves, rest) == 0) {
                /* ok */
            } else {
                script_fail(s, a, "moves are \"%s\", expected \"%s\"", moves, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_moves_count") == 0) {
            int n = 0;
            if (!script_arg_int(rest, &n, NULL)) {
                script_fail(s, a, "expect_moves_count expects a number");
                return;
            }
            if (a->g.move_count != n) {
                script_fail(s, a, "move count is %d, expected %d", a->g.move_count, n);
                return;
            }
        } else if (strcmp(cmd, "expect_selected") == 0) {
            char cur[8];
            if (a->g.selected == NO_SQUARE) snprintf(cur, sizeof(cur), "none");
            else gui_square_name(a->g.selected, cur);
            if (strcasecmp(cur, rest) != 0) {
                script_fail(s, a, "selected square is %s, expected %s", cur, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_legal") == 0) {
            char legal[600];
            legal_csv(&a->g, legal, sizeof(legal));
            if (strcmp(legal, rest) != 0) {
                script_fail(s, a, "legal moves are \"%s\", expected \"%s\"", legal, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_promo") == 0) {
            int n = 0;
            if (!script_arg_int(rest, &n, NULL) || a->g.promo_active != (n != 0)) {
                script_fail(s, a, "promotion overlay is %d, expected %s",
                            a->g.promo_active ? 1 : 0, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_flip") == 0) {
            int n = 0;
            if (!script_arg_int(rest, &n, NULL) || a->g.flipped != (n != 0)) {
                script_fail(s, a, "flip is %d, expected %s",
                            a->g.flipped ? 1 : 0, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_human") == 0) {
            const char *cur = a->g.human_color == WHITE ? "White" : "Black";
            if (strcasecmp(cur, rest) != 0) {
                script_fail(s, a, "human color is %s, expected %s", cur, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_engine_alive") == 0) {
            int n = 0;
            if (!script_arg_int(rest, &n, NULL) || a->engine_live != (n != 0)) {
                script_fail(s, a, "engine alive is %d, expected %s",
                            a->engine_live ? 1 : 0, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_result") == 0) {
            const char *cur = gui_result_name(a->g.result);
            if (strcmp(cur, rest) != 0) {
                script_fail(s, a, "result is %s, expected %s", cur, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_error") == 0) {
            if (strstr(a->g.engine_error, rest) == NULL) {
                script_fail(s, a, "engine error is \"%s\", expected to contain \"%s\"",
                            a->g.engine_error[0] ? a->g.engine_error : "", rest);
                return;
            }
        } else if (strcmp(cmd, "expect_info") == 0) {
            char info[256];
            gui_game_engine_info_text(&a->g, info, sizeof(info));
            if (strstr(info, rest) == NULL) {
                script_fail(s, a, "engine info is \"%s\", expected to contain \"%s\"",
                            info, rest);
                return;
            }
        } else if (strcmp(cmd, "expect_thinking") == 0) {
            int n = 0;
            if (!script_arg_int(rest, &n, NULL) || a->g.thinking != (n != 0)) {
                script_fail(s, a, "thinking is %d, expected %s",
                            a->g.thinking ? 1 : 0, rest);
                return;
            }
        } else if (strcmp(cmd, "click") == 0) {
            int x = 0, y = 0;
            if (sscanf(rest, "%d %d", &x, &y) != 2) {
                script_fail(s, a, "click expects two coordinates");
                return;
            }
            push_click(a, x, y);
            return;
        } else if (strcmp(cmd, "clicksq") == 0) {
            int sq = parse_square_arg(rest);
            if (sq == NO_SQUARE) {
                script_fail(s, a, "clicksq expects a square like e2");
                return;
            }
            int x, y, w, h;
            gui_square_rect(&a->layout, sq, a->g.flipped, &x, &y, &w, &h);
            push_click(a, x + w / 2, y + h / 2);
            return;
        } else if (strcmp(cmd, "clickpromo") == 0) {
            if (!a->g.promo_active) {
                script_fail(s, a, "clickpromo: promotion overlay is not open");
                return;
            }
            if (strcmp(rest, "cancel") == 0) {
                push_click(a, 8, 8);
                return;
            }
            int want = -1;
            switch (tolower((unsigned char)rest[0])) {
            case 'q': want = QUEEN; break;
            case 'r': want = ROOK; break;
            case 'b': want = BISHOP; break;
            case 'n': want = KNIGHT; break;
            default: break;
            }
            int idx = -1;
            for (int i = 0; i < 4; i++) {
                if (gui_promo_types[i] == want) idx = i;
            }
            if (idx < 0) {
                script_fail(s, a, "clickpromo expects q, r, b, n or cancel");
                return;
            }
            GuiRect choices[4], card;
            gui_promo_layout(&a->layout, choices, &card);
            push_click(a, choices[idx].x + choices[idx].w / 2,
                       choices[idx].y + choices[idx].h / 2);
            return;
        } else if (strcmp(cmd, "clickui") == 0) {
            const GuiRect *r = NULL;
            if (strcmp(rest, "new") == 0) r = &a->layout.new_game;
            else if (strcmp(rest, "undo") == 0) r = &a->layout.undo;
            else if (strcmp(rest, "flip") == 0) r = &a->layout.flip;
            else if (strcmp(rest, "white") == 0) r = &a->layout.play_white;
            else if (strcmp(rest, "black") == 0) r = &a->layout.play_black;
            else if (strcmp(rest, "time_dec") == 0) r = &a->layout.time_dec;
            else if (strcmp(rest, "time_inc") == 0) r = &a->layout.time_inc;
            if (!r) {
                script_fail(s, a, "clickui expects new|undo|flip|white|black|time_dec|time_inc");
                return;
            }
            push_click(a, r->x + r->w / 2, r->y + r->h / 2);
            return;
        } else if (strcmp(cmd, "key") == 0) {
            SDL_Keycode kc = 0;
            if (strcmp(rest, "n") == 0) kc = SDLK_n;
            else if (strcmp(rest, "u") == 0) kc = SDLK_u;
            else if (strcmp(rest, "f") == 0) kc = SDLK_f;
            else if (strcmp(rest, "q") == 0) kc = SDLK_q;
            else if (strcmp(rest, "escape") == 0) kc = SDLK_ESCAPE;
            if (!kc) {
                script_fail(s, a, "key expects n|u|f|q|escape");
                return;
            }
            push_key(a, kc);
            return;
        } else if (strcmp(cmd, "screenshot") == 0) {
            if (!*rest) {
                script_fail(s, a, "screenshot expects a path");
                return;
            }
            if (!app_capture_screenshot(a, rest)) {
                script_fail(s, a, "screenshot to '%s' failed", rest);
                return;
            }
        } else if (strcmp(cmd, "print_state") == 0) {
            print_state(a);
        } else {
            script_fail(s, a, "unknown command '%s'", cmd);
            return;
        }
    }
}

static void script_free(Script *s) {
    if (s->lines) {
        for (int i = 0; i < s->nlines; i++) free(s->lines[i]);
        free(s->lines);
    }
    memset(s, 0, sizeof(*s));
}

static bool script_add_line(Script *s, const char *line) {
    char **nl = realloc(s->lines, (size_t)(s->nlines + 1) * sizeof(char *));
    if (!nl) return false;
    s->lines = nl;
    s->lines[s->nlines] = strdup(line);
    if (!s->lines[s->nlines]) return false;
    s->nlines++;
    return true;
}

static bool script_load_file(Script *s, const char *path, char *err, size_t errsz) {
    memset(s, 0, sizeof(*s));
    s->name = path;
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errsz, "could not open script '%s': %s", path, strerror(errno));
        return false;
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (!script_add_line(s, line)) {
            free(line);
            fclose(f);
            script_free(s);
            snprintf(err, errsz, "out of memory reading script");
            return false;
        }
    }
    free(line);
    fclose(f);
    return true;
}

static bool script_load_text(Script *s, const char *text, const char *name) {
    memset(s, 0, sizeof(*s));
    s->name = name;
    char *copy = strdup(text);
    if (!copy) return false;
    char *save = NULL;
    char *tok = strtok_r(copy, "\n", &save);
    while (tok) {
        if (!script_add_line(s, tok)) {
            free(copy);
            script_free(s);
            return false;
        }
        tok = strtok_r(NULL, "\n", &save);
    }
    free(copy);
    return true;
}

static int app_run_script(App *a, Script *s) {
    int64_t start = now_ms();
    while (!s->finished && !s->failed && !a->quit && !g_signal_quit) {
        app_tick(a);
        script_step(a, s);
        if (!s->finished && !s->failed && !a->quit) {
            if (now_ms() - start > 120000) {
                script_fail(s, a, "global script timeout");
                break;
            }
            sleep_ms(2);
        }
    }
    if (s->failed) return 1;
    if (g_signal_quit) return 0;
    return a->exit_code;
}

static const char *SMOKE_SCRIPT =
    "expect_status Your move\n"
    "expect_moves_count 0\n"
    "clicksq e2\n"
    "expect_selected e2\n"
    "expect_legal e2e3,e2e4\n"
    "clicksq e4\n"
    "wait_idle 15000\n"
    "expect_moves_count 2\n"
    "expect_status Your move\n"
    "expect_engine_alive 1\n"
    "expect_info depth\n"
    "clickui undo\n"
    "expect_moves_count 0\n"
    "expect_status Your move\n"
    "clickui undo\n"
    "expect_moves_count 0\n"
    "clickui flip\n"
    "expect_flip 1\n"
    "clickui flip\n"
    "expect_flip 0\n"
    "clickui black\n"
    "wait_idle 15000\n"
    "expect_human Black\n"
    "expect_flip 1\n"
    "expect_moves_count 1\n"
    "expect_status Your move\n"
    "clickui white\n"
    "expect_human White\n"
    "expect_flip 0\n"
    "expect_moves_count 0\n"
    "expect_status Your move\n";

static const char *DEMO_DEFAULT_MOVES = "e2e4 e7e5 g1f3 b8c6 f1c4 f8c5 d2d3";

/* Applies the scripted demo move list (both sides), lets the engine reply if
 * it is the engine's turn, and optionally pre-selects a square. */
static bool app_run_demo(App *a) {
    const char *moves = a->demo_moves ? a->demo_moves : DEMO_DEFAULT_MOVES;
    char *copy = strdup(moves);
    if (!copy) return false;
    char *save = NULL;
    char *tok = strtok_r(copy, " \t\r\n", &save);
    while (tok) {
        if (a->g.result != GUI_RESULT_ONGOING) {
            fprintf(stderr, "mini-chess-gui: demo move '%s' ignored: game is over\n", tok);
            free(copy);
            return false;
        }
        if (!gui_game_apply_uci(&a->g, tok)) {
            fprintf(stderr, "mini-chess-gui: illegal demo move '%s'\n", tok);
            free(copy);
            return false;
        }
        tok = strtok_r(NULL, " \t\r\n", &save);
    }
    free(copy);
    a->last_seen_moves = a->g.move_count;
    a->history_follow = true;
    a->history_scroll = 0;

    if (a->g.result == GUI_RESULT_ONGOING && a->g.pos.side != a->g.human_color &&
        a->engine_live && !a->g.engine_error[0]) {
        if (!app_wait_idle(a, (int64_t)a->movetime_ms * 2 + 12000)) {
            fprintf(stderr, "mini-chess-gui: engine did not reply during demo\n");
        }
    }
    if (a->select_arg && a->select_arg[0]) {
        int sq = parse_square_arg(a->select_arg);
        if (sq == NO_SQUARE) {
            fprintf(stderr, "mini-chess-gui: --select expects a square like e2\n");
            return false;
        }
        gui_game_select_square(&a->g, sq);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Startup, cleanup and main                                           */
/* ------------------------------------------------------------------ */

static void app_cleanup(App *a) {
    if (!a) return;
    gui_engine_shutdown(&a->eng, 400);
    a->engine_live = false;
    for (int p = 0; p < 12; p++) {
        if (a->pieces[p]) {
            SDL_DestroyTexture(a->pieces[p]);
            a->pieces[p] = NULL;
        }
    }
    free_text_cache(a);
    free_shape_cache(a);
    close_fonts(a);
    if (a->cursor_arrow) SDL_FreeCursor(a->cursor_arrow);
    if (a->cursor_hand) SDL_FreeCursor(a->cursor_hand);
    a->cursor_arrow = a->cursor_hand = NULL;
    if (a->ren) SDL_DestroyRenderer(a->ren);
    if (a->win) SDL_DestroyWindow(a->win);
    a->ren = NULL;
    a->win = NULL;
    free(a->cmdbuf);
    a->cmdbuf = NULL;
    free(a->engine_arg);
    free(a->fen_arg);
    free(a->demo_moves);
    free(a->select_arg);
    free(a->font_arg);
    free(a->assets_arg);
    free(a->screenshot_arg);
    free(a->script_file);
    free(a->state_file);
    TTF_Quit();
    if (a->img_started) IMG_Quit();
    SDL_Quit();
}

static bool file_readable(const char *path) {
    return access(path, R_OK) == 0;
}

static bool font_has_chess_glyphs(const char *path) {
    TTF_Font *f = TTF_OpenFont(path, 40);
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < 12; i++) {
        if (!TTF_GlyphIsProvided(f, (Uint16)(0x2654 + i))) {
            ok = false;
            break;
        }
    }
    TTF_CloseFont(f);
    return ok;
}

static bool find_font(App *a, const char *override_path, char *err, size_t errsz) {
    static const char *candidates[] = {
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSansCondensed.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed.ttf",
        "/usr/share/fonts/gnu-free/FreeSans.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        NULL
    };
    a->font_path[0] = '\0';
    if (override_path) {
        if (!file_readable(override_path)) {
            snprintf(err, errsz, "cannot read font '%s'", override_path);
            return false;
        }
        if (!font_has_chess_glyphs(override_path)) {
            snprintf(err, errsz,
                     "font '%s' does not provide the Unicode chess glyphs U+2654-U+265F",
                     override_path);
            return false;
        }
        snprintf(a->font_path, sizeof(a->font_path), "%s", override_path);
    } else {
        for (int i = 0; candidates[i]; i++) {
            if (file_readable(candidates[i]) && font_has_chess_glyphs(candidates[i])) {
                snprintf(a->font_path, sizeof(a->font_path), "%s", candidates[i]);
                break;
            }
        }
        if (!a->font_path[0]) {
            snprintf(err, errsz,
                     "no TrueType font with Unicode chess glyphs found; "
                     "install fonts-dejavu-core or pass --font PATH");
            return false;
        }
    }
    /* Look for a bold companion next to the regular face. */
    snprintf(a->bold_path, sizeof(a->bold_path), "%s", a->font_path);
    const char *slash = strrchr(a->font_path, '/');
    if (slash) {
        char dir[512];
        size_t dlen = (size_t)(slash - a->font_path);
        if (dlen >= sizeof(dir)) dlen = sizeof(dir) - 1;
        memcpy(dir, a->font_path, dlen);
        dir[dlen] = '\0';
        char cand[600];
        snprintf(cand, sizeof(cand), "%s/DejaVuSans-Bold.ttf", dir);
        if (file_readable(cand)) snprintf(a->bold_path, sizeof(a->bold_path), "%s", cand);
    }
    return true;
}

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage: mini-chess-gui [options]\n"
            "\n"
            "A graphical SDL2 board for the mini-chess UCI engine.  By default the GUI\n"
            "looks for the engine next to its own binary, then ./mini-chess, then PATH.\n"
            "\n"
            "Options:\n"
            "  --engine PATH        UCI engine to spawn (default: auto-detect mini-chess)\n"
            "  --movetime MS        engine time per move in milliseconds (default 1000)\n"
            "  --fen FEN            start from a FEN instead of the initial position\n"
            "  --human-color C      play as white or black (default: side to move, else white)\n"
            "  --font PATH          TrueType font with chess glyphs (fallback, default: DejaVu Sans)\n"
            "  --assets DIR         directory with wK.png..bP.png piece sprites\n"
            "  --demo-moves \"...\"   space-separated UCI moves applied on startup (both sides);\n"
            "                       the engine replies if it is its turn afterwards\n"
            "  --select SQUARE      select a square after the demo moves (e.g. g1)\n"
            "  --demo               play --demo-moves (default Italian setup) on startup\n"
            "  --screenshot PATH    render a frame, save PPM/PNG, then exit\n"
            "  --script-file PATH   run a scripted UI test session and exit\n"
            "  --smoke              run the built-in smoke test and exit\n"
            "  --state-file PATH    continuously write game state to PATH (for tooling)\n"
            "  --help               show this help and exit\n"
            "\n"
            "Interactive controls:\n"
            "  Mouse: click a piece, then a highlighted destination; click a promotion\n"
            "  choice; buttons New Game / Undo / Flip Board / White / Black / time.\n"
            "  Keyboard: N new game, U undo, F flip board, Esc cancel promotion / quit, Q quit.\n"
            "  Mouse wheel scrolls the move list.\n");
}

static bool parse_positive_int(const char *s, int lo, int hi, int *out) {
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < lo || v > hi) return false;
    *out = (int)v;
    return true;
}

int main(int argc, char **argv) {
    gui_logic_init();
    App *a = calloc(1, sizeof(*a));
    if (!a) {
        fprintf(stderr, "mini-chess-gui: out of memory\n");
        return 1;
    }
    a->mouse_x = -100;
    a->mouse_y = -100;
    a->movetime_ms = 1000;
    gui_engine_init(&a->eng);
    gui_layout_init(&a->layout);
    char human_arg[16] = "";
    int rc = 0;

    /* ---- argument parsing ---- */
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char *val = NULL;
#define NEXT_VAL()                                                             \
    do {                                                                       \
        if (i + 1 >= argc) {                                                   \
            fprintf(stderr, "mini-chess-gui: %s requires a value\n", arg);     \
            goto usage_error;                                                  \
        }                                                                      \
        val = argv[++i];                                                       \
    } while (0)
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            free(a);
            return 0;
        } else if (strcmp(arg, "--engine") == 0) {
            NEXT_VAL();
            free(a->engine_arg);
            a->engine_arg = strdup(val);
            a->has_engine_arg = true;
        } else if (strcmp(arg, "--movetime") == 0) {
            NEXT_VAL();
            if (!parse_positive_int(val, 10, 600000, &a->movetime_ms)) {
                fprintf(stderr, "mini-chess-gui: --movetime expects 10..600000 ms\n");
                goto usage_error;
            }
            a->movetime_explicit = true;
        } else if (strcmp(arg, "--fen") == 0) {
            NEXT_VAL();
            free(a->fen_arg);
            a->fen_arg = strdup(val);
        } else if (strcmp(arg, "--human-color") == 0) {
            NEXT_VAL();
            snprintf(human_arg, sizeof(human_arg), "%s", val);
        } else if (strcmp(arg, "--font") == 0) {
            NEXT_VAL();
            free(a->font_arg);
            a->font_arg = strdup(val);
        } else if (strcmp(arg, "--assets") == 0) {
            NEXT_VAL();
            free(a->assets_arg);
            a->assets_arg = strdup(val);
        } else if (strcmp(arg, "--demo-moves") == 0) {
            NEXT_VAL();
            free(a->demo_moves);
            a->demo_moves = strdup(val);
        } else if (strcmp(arg, "--select") == 0) {
            NEXT_VAL();
            free(a->select_arg);
            a->select_arg = strdup(val);
        } else if (strcmp(arg, "--demo") == 0) {
            a->demo_flag = true;
        } else if (strcmp(arg, "--screenshot") == 0) {
            NEXT_VAL();
            free(a->screenshot_arg);
            a->screenshot_arg = strdup(val);
        } else if (strcmp(arg, "--script-file") == 0) {
            NEXT_VAL();
            free(a->script_file);
            a->script_file = strdup(val);
        } else if (strcmp(arg, "--smoke") == 0) {
            a->smoke_flag = true;
        } else if (strcmp(arg, "--state-file") == 0) {
            NEXT_VAL();
            free(a->state_file);
            a->state_file = strdup(val);
        } else {
            fprintf(stderr, "mini-chess-gui: unknown option '%s'\n", arg);
            goto usage_error;
        }
#undef NEXT_VAL
    }
    if (a->smoke_flag && !a->movetime_explicit) a->movetime_ms = 150;

    /* Validate FEN before opening a window or spawning an engine. */
    int human_color = -1;
    if (human_arg[0]) {
        if (strcasecmp(human_arg, "white") == 0 || strcmp(human_arg, "w") == 0) {
            human_color = WHITE;
        } else if (strcasecmp(human_arg, "black") == 0 || strcmp(human_arg, "b") == 0) {
            human_color = BLACK;
        } else {
            fprintf(stderr, "mini-chess-gui: --human-color expects white or black\n");
            goto usage_error;
        }
    }
    if (a->select_arg && a->select_arg[0] && parse_square_arg(a->select_arg) == NO_SQUARE) {
        fprintf(stderr, "mini-chess-gui: --select expects a square like e2\n");
        goto usage_error;
    }
    {
        Position probe;
        char ferr[160] = "";
        if (a->fen_arg && !fen_parse(a->fen_arg, &probe, ferr, sizeof(ferr))) {
            fprintf(stderr, "mini-chess-gui: invalid FEN: %s\n",
                    ferr[0] ? ferr : "parse error");
            goto usage_error;
        }
    }
    {
        char err[200] = "";
        if (!gui_game_init(&a->g, human_color, a->fen_arg,
                           err, sizeof(err))) {
            fprintf(stderr, "mini-chess-gui: %s\n", err);
            goto usage_error;
        }
    }
    if (a->script_file) {
        FILE *sf = fopen(a->script_file, "r");
        if (!sf) {
            fprintf(stderr, "mini-chess-gui: could not open script '%s': %s\n",
                    a->script_file, strerror(errno));
            goto usage_error;
        }
        fclose(sf);
    }

    /* Signals and lifecycle. */
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "mini-chess-gui: SDL_Init failed: %s\n", SDL_GetError());
        rc = 1;
        goto shutdown_early;
    }
    if (TTF_Init() != 0) {
        fprintf(stderr, "mini-chess-gui: TTF_Init failed: %s\n", TTF_GetError());
        rc = 1;
        goto shutdown_early;
    }
    {
        int img_flags = IMG_Init(IMG_INIT_PNG);
        a->img_started = true;
        a->img_png = (img_flags & IMG_INIT_PNG) != 0;
    }
    {
        char err[256] = "";
        if (!find_font(a, a->font_arg, err, sizeof(err))) {
            fprintf(stderr, "mini-chess-gui: %s\n", err);
            rc = 1;
            goto shutdown_early;
        }
    }
    int win_flags = SDL_WINDOW_RESIZABLE;
    a->win = SDL_CreateWindow("mini-chess", SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED, GUI_WINDOW_W, GUI_WINDOW_H,
                              win_flags);
    if (!a->win) {
        fprintf(stderr, "mini-chess-gui: could not create window: %s\n", SDL_GetError());
        rc = 1;
        goto shutdown_early;
    }
    SDL_SetWindowMinimumSize(a->win, 840, 570);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    a->ren = SDL_CreateRenderer(a->win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!a->ren) {
        a->ren = SDL_CreateRenderer(a->win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!a->ren) {
        a->ren = SDL_CreateRenderer(a->win, -1, 0);
    }
    if (!a->ren) {
        fprintf(stderr, "mini-chess-gui: could not create renderer: %s\n", SDL_GetError());
        rc = 1;
        goto shutdown_early;
    }
    SDL_SetRenderDrawBlendMode(a->ren, SDL_BLENDMODE_BLEND);
    SDL_RenderSetLogicalSize(a->ren, GUI_WINDOW_W, GUI_WINDOW_H);
    if (!build_piece_textures(a)) {
        fprintf(stderr, "mini-chess-gui: could not render chess glyphs with '%s'\n",
                a->font_path);
        rc = 1;
        goto shutdown_early;
    }
    a->cursor_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    a->cursor_hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);

    a->cmdbuf_cap = (size_t)MAX_HISTORY * 7 + 512;
    a->cmdbuf = malloc(a->cmdbuf_cap);
    if (!a->cmdbuf) {
        fprintf(stderr, "mini-chess-gui: out of memory\n");
        rc = 1;
        goto shutdown_early;
    }

    /* Engine startup. */
    {
        char err[256] = "";
        if (app_start_engine(a, err, sizeof(err))) {
            a->engine_live = true;
        } else {
            app_set_engine_error(a, err, false);
            fprintf(stderr, "mini-chess-gui: %s\n", err);
        }
    }

    /* Demo mode / screenshot preparation. */
    if (a->demo_flag || a->demo_moves || a->select_arg) {
        if (!app_run_demo(a)) {
            rc = 1;
            goto shutdown_early;
        }
    }
    if (a->screenshot_arg) {
        app_sync_state_file(a);
        if (!app_capture_screenshot(a, a->screenshot_arg)) {
            rc = 1;
        }
        goto shutdown_early;
    }

    if (a->smoke_flag) {
        Script sc;
        if (!script_load_text(&sc, SMOKE_SCRIPT, "smoke")) {
            fprintf(stderr, "mini-chess-gui: out of memory\n");
            rc = 1;
            goto shutdown_early;
        }
        rc = app_run_script(a, &sc);
        script_free(&sc);
        goto shutdown_early;
    }
    if (a->script_file) {
        Script sc;
        char err[256] = "";
        if (!script_load_file(&sc, a->script_file, err, sizeof(err))) {
            fprintf(stderr, "mini-chess-gui: %s\n", err);
            rc = 1;
            goto shutdown_early;
        }
        rc = app_run_script(a, &sc);
        script_free(&sc);
        goto shutdown_early;
    }

    /* Interactive loop, capped at roughly 60 FPS. */
    while (!a->quit && !g_signal_quit) {
        Uint32 frame_start = SDL_GetTicks();
        app_tick(a);
        if (a->quit) break;
        app_draw_frame(a);
        SDL_RenderPresent(a->ren);
        Uint32 elapsed = SDL_GetTicks() - frame_start;
        if (elapsed < 16) SDL_Delay(16 - elapsed);
    }
    rc = a->exit_code;

shutdown_early:
    app_cleanup(a);
    free(a);
    return rc;

usage_error:
    print_usage(stderr);
    app_cleanup(a);
    free(a);
    return 2;
}
