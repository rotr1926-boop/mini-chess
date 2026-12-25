/*
 * mini-chess-gui - minimal non-blocking UCI engine subprocess wrapper.
 *
 * The engine is spawned with fork + pipes + exec, stdout is read without
 * blocking (poll/read per frame), and lines are delivered through a callback.
 * No threads are needed on the GUI side.  shutdown() asks the engine to quit
 * and always reaps the child (SIGTERM/SIGKILL fallbacks) so no orphan is left.
 */
#ifndef MINI_CHESS_GUI_ENGINE_H
#define MINI_CHESS_GUI_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct {
    pid_t pid;      /* > 0 while the child has not been reaped */
    int in_fd;      /* engine stdin, -1 when closed */
    int out_fd;     /* engine stdout (non-blocking), -1 when closed */
    bool alive;     /* executable is running and stdout is open */
    bool eof;
    bool have_status;
    int exit_code;  /* valid when have_status && term_sig == 0 */
    int term_sig;   /* > 0 when terminated by a signal */
    char name[64];  /* engine name from "id name ..." during handshake */
    char buf[8192];
    size_t buf_len;
} GuiEngine;

typedef void (*GuiEngineLineFn)(const char *line, void *ud);

/* Spawns the engine.  engine_arg == NULL searches, in order, a "mini-chess"
 * binary next to the running executable, "./mini-chess", then "mini-chess"
 * on PATH.  On failure returns false and writes a human-readable message. */
bool gui_engine_start(GuiEngine *e, const char *engine_arg,
                      char *err, size_t errsz);

/* Sends one UCI command line.  Returns false if the pipe is closed. */
bool gui_engine_send(GuiEngine *e, const char *line);

/* Blocking UCI handshake with timeouts: "uci" -> uciok, "isready" -> readyok,
 * then "ucinewgame".  On failure the process is left for the caller to
 * shut down; err describes what went wrong. */
bool gui_engine_handshake(GuiEngine *e, int timeout_ms,
                          char *err, size_t errsz);

/* Non-blocking read/poll of engine stdout; complete lines go to cb.  On EOF
 * the engine is marked not alive and reaped if it has exited. */
void gui_engine_poll(GuiEngine *e, GuiEngineLineFn cb, void *ud);

/* Sends "quit" (if still alive), waits up to grace_ms, then terminates and
 * reaps the child.  Always safe to call, including on a fresh/zeroed struct
 * only if gui_engine_init() was called. */
void gui_engine_init(GuiEngine *e);
void gui_engine_shutdown(GuiEngine *e, int grace_ms);

/* Immediately SIGKILL and reap the child. */
void gui_engine_kill(GuiEngine *e);

/* Human-readable description of how the process ended. */
void gui_engine_exit_text(const GuiEngine *e, char *out, size_t outsz);

#endif /* MINI_CHESS_GUI_ENGINE_H */
