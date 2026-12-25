#define _POSIX_C_SOURCE 200809L

/*
 * mini-chess-gui - non-blocking UCI engine subprocess wrapper.
 */
#include "gui_engine.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        /* keep sleeping the remainder */
    }
}

void gui_engine_init(GuiEngine *e) {
    memset(e, 0, sizeof(*e));
    e->pid = -1;
    e->in_fd = -1;
    e->out_fd = -1;
}

static void record_status(GuiEngine *e, int status) {
    e->have_status = true;
    if (WIFEXITED(status)) {
        e->exit_code = WEXITSTATUS(status);
        e->term_sig = 0;
    } else if (WIFSIGNALED(status)) {
        e->term_sig = WTERMSIG(status);
        e->exit_code = 0;
    } else {
        e->exit_code = -1;
        e->term_sig = 0;
    }
}

/* Reaps the child if it has already exited; leaves pid alone otherwise. */
static void reap_nonblock(GuiEngine *e) {
    if (e->pid <= 0) return;
    int status = 0;
    pid_t r;
    do {
        r = waitpid(e->pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);
    if (r == e->pid) {
        record_status(e, status);
        e->pid = -1;
    }
}

bool gui_engine_start(GuiEngine *e, const char *engine_arg,
                      char *err, size_t errsz) {
    gui_engine_init(e);
    if (err && errsz) err[0] = '\0';

    const char *cands[4];
    int ncand = 0;
    char exe_buf[1024];
    char sibling[1100];
    bool explicit_path = (engine_arg != NULL && *engine_arg != '\0');

    if (explicit_path) {
        cands[ncand++] = engine_arg;
    } else {
        ssize_t n = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
        if (n > 0) {
            exe_buf[n] = '\0';
            char *slash = strrchr(exe_buf, '/');
            if (slash) {
                *slash = '\0';
                int w = snprintf(sibling, sizeof(sibling), "%s/mini-chess", exe_buf);
                if (w > 0 && (size_t)w < sizeof(sibling)) {
                    cands[ncand++] = sibling;
                }
            }
        }
        cands[ncand++] = "./mini-chess";
        cands[ncand++] = "mini-chess";
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        snprintf(err, errsz, "could not create pipes: %s", strerror(errno));
        goto fail_pipes;
    }

    /* Make sure SIGPIPE cannot kill the GUI if the engine goes away. */
    signal(SIGPIPE, SIG_IGN);

    pid_t pid = fork();
    if (pid < 0) {
        snprintf(err, errsz, "could not fork engine process: %s", strerror(errno));
        goto fail_pipes;
    }
    if (pid == 0) {
        /* Child: wire stdin/stdout, silence stderr, then exec candidates. */
        signal(SIGPIPE, SIG_DFL);
        if (dup2(in_pipe[0], STDIN_FILENO) < 0 ||
            dup2(out_pipe[1], STDOUT_FILENO) < 0) {
            _exit(126);
        }
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);
        if (in_pipe[0] > 2) close(in_pipe[0]);
        if (in_pipe[1] > 2) close(in_pipe[1]);
        if (out_pipe[0] > 2) close(out_pipe[0]);
        if (out_pipe[1] > 2) close(out_pipe[1]);
        if (err_pipe[0] > 2) close(err_pipe[0]);

        char *argv[2];
        argv[1] = NULL;
        for (int i = 0; i < ncand; i++) {
            argv[0] = (char *)cands[i];
            if (strchr(cands[i], '/') != NULL) {
                execv(cands[i], argv);
            } else {
                execvp(cands[i], argv);
            }
        }
        int en = errno ? errno : ENOENT;
        ssize_t ignored = write(err_pipe[1], &en, sizeof(en));
        (void)ignored;
        _exit(127);
    }

    /* Parent: close child ends and wait for exec success/failure. */
    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    in_pipe[0] = out_pipe[1] = err_pipe[1] = -1;

    int child_errno = 0;
    ssize_t n;
    do {
        n = read(err_pipe[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    close(err_pipe[0]);
    err_pipe[0] = -1;

    if (n == (ssize_t)sizeof(child_errno)) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        close(in_pipe[1]);
        close(out_pipe[1]);
        in_pipe[1] = out_pipe[1] = -1;
        const char *msg = strerror(child_errno);
        if (explicit_path) {
            snprintf(err, errsz, "could not start engine '%s': %s", engine_arg, msg);
        } else {
            snprintf(err, errsz,
                     "could not start engine (tried %s, ./mini-chess, mini-chess): %s",
                     ncand > 0 ? cands[0] : "mini-chess", msg);
        }
        return false;
    }

    int flags = fcntl(out_pipe[0], F_GETFL, 0);
    if (flags >= 0) fcntl(out_pipe[0], F_SETFL, flags | O_NONBLOCK);
    int iflags = fcntl(in_pipe[1], F_GETFL, 0);
    if (iflags >= 0) fcntl(in_pipe[1], F_SETFL, iflags & ~O_NONBLOCK);

    e->pid = pid;
    e->in_fd = in_pipe[1];
    e->out_fd = out_pipe[0];
    e->alive = true;
    e->eof = false;
    e->buf_len = 0;
    return true;

fail_pipes:
    for (int i = 0; i < 2; i++) {
        if (in_pipe[i] >= 0) close(in_pipe[i]);
        if (out_pipe[i] >= 0) close(out_pipe[i]);
        if (err_pipe[i] >= 0) close(err_pipe[i]);
    }
    return false;
}

static bool write_all(int fd, const char *data, size_t len) {
    while (len > 0) {
        ssize_t w = write(fd, data, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        data += w;
        len -= (size_t)w;
    }
    return true;
}

bool gui_engine_send(GuiEngine *e, const char *line) {
    if (!e || !line || e->in_fd < 0) return false;
    if (!write_all(e->in_fd, line, strlen(line))) return false;
    if (!write_all(e->in_fd, "\n", 1)) return false;
    return true;
}

static void deliver_line(GuiEngine *e, char *line, GuiEngineLineFn cb, void *ud) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        line[--len] = '\0';
    }
    if (cb) cb(line, ud);
    (void)e;
}

static void feed_bytes(GuiEngine *e, const char *data, size_t n,
                       GuiEngineLineFn cb, void *ud) {
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\n') {
            e->buf[e->buf_len] = '\0';
            char line[sizeof(e->buf)];
            memcpy(line, e->buf, e->buf_len + 1);
            e->buf_len = 0;
            deliver_line(e, line, cb, ud);
        } else if (e->buf_len + 1 < sizeof(e->buf)) {
            e->buf[e->buf_len++] = c;
        } else {
            /* Overlong line: flush the full buffer as one line. */
            e->buf[e->buf_len] = '\0';
            char line[sizeof(e->buf)];
            memcpy(line, e->buf, e->buf_len + 1);
            e->buf_len = 0;
            deliver_line(e, line, cb, ud);
        }
    }
}

static void engine_close_output(GuiEngine *e, GuiEngineLineFn cb, void *ud) {
    if (e->out_fd >= 0) close(e->out_fd);
    e->out_fd = -1;
    if (e->buf_len > 0) {
        e->buf[e->buf_len] = '\0';
        char line[sizeof(e->buf)];
        memcpy(line, e->buf, e->buf_len + 1);
        e->buf_len = 0;
        deliver_line(e, line, cb, ud);
    }
    e->alive = false;
    e->eof = true;
    reap_nonblock(e);
}

void gui_engine_poll(GuiEngine *e, GuiEngineLineFn cb, void *ud) {
    if (!e || e->out_fd < 0) return;
    char tmp[4096];
    for (;;) {
        ssize_t n = read(e->out_fd, tmp, sizeof(tmp));
        if (n > 0) {
            feed_bytes(e, tmp, (size_t)n, cb, ud);
            continue;
        }
        if (n == 0) {
            engine_close_output(e, cb, ud);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        engine_close_output(e, cb, ud);
        return;
    }
}

typedef struct {
    bool got_uciok;
    bool got_readyok;
    char name[64];
} HandshakeState;

static void handshake_line(const char *line, void *ud) {
    HandshakeState *hs = (HandshakeState *)ud;
    if (strcmp(line, "uciok") == 0) {
        hs->got_uciok = true;
    } else if (strcmp(line, "readyok") == 0) {
        hs->got_readyok = true;
    } else if (strncmp(line, "id name ", 8) == 0) {
        snprintf(hs->name, sizeof(hs->name), "%s", line + 8);
    }
}

static bool wait_for_handshake_line(GuiEngine *e, HandshakeState *hs,
                                    bool want_ready, int timeout_ms,
                                    char *err, size_t errsz) {
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        gui_engine_poll(e, handshake_line, hs);
        if (want_ready ? hs->got_readyok : hs->got_uciok) return true;
        if (!e->alive) {
            snprintf(err, errsz, "engine exited during UCI handshake");
            return false;
        }
        int64_t remaining = deadline - now_ms();
        if (remaining <= 0) {
            snprintf(err, errsz, "engine did not answer UCI '%s' within %d ms",
                     want_ready ? "isready" : "uci", timeout_ms);
            return false;
        }
        struct pollfd pfd;
        pfd.fd = e->out_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int r = poll(&pfd, 1, (int)remaining);
        if (r < 0 && errno != EINTR) {
            snprintf(err, errsz, "poll failed during UCI handshake: %s",
                     strerror(errno));
            return false;
        }
    }
}

bool gui_engine_handshake(GuiEngine *e, int timeout_ms,
                          char *err, size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (!e->alive) {
        snprintf(err, errsz, "engine is not running");
        return false;
    }
    HandshakeState hs;
    memset(&hs, 0, sizeof(hs));
    if (!gui_engine_send(e, "uci")) {
        snprintf(err, errsz, "could not send UCI handshake command");
        return false;
    }
    if (!wait_for_handshake_line(e, &hs, false, timeout_ms, err, errsz)) {
        return false;
    }
    if (!gui_engine_send(e, "isready")) {
        snprintf(err, errsz, "could not send UCI ready command");
        return false;
    }
    if (!wait_for_handshake_line(e, &hs, true, timeout_ms, err, errsz)) {
        return false;
    }
    if (!gui_engine_send(e, "ucinewgame")) {
        snprintf(err, errsz, "could not send UCI ucinewgame command");
        return false;
    }
    snprintf(e->name, sizeof(e->name), "%s", hs.name[0] ? hs.name : "UCI engine");
    return true;
}

static void finish_engine(GuiEngine *e, bool send_quit, int grace_ms) {
    if (send_quit && e->pid > 0 && e->in_fd >= 0) {
        const char *q = "quit\n";
        ssize_t ignored = write(e->in_fd, q, strlen(q));
        (void)ignored;
    }
    if (e->in_fd >= 0) {
        close(e->in_fd);
        e->in_fd = -1;
    }

    if (e->pid > 0) {
        int64_t deadline = now_ms() + (grace_ms > 0 ? grace_ms : 0);
        int status = 0;
        bool reaped = false;
        for (;;) {
            /* Drain stdout so a chatty engine cannot block on a full pipe. */
            if (e->out_fd >= 0) {
                char tmp[1024];
                for (;;) {
                    ssize_t n = read(e->out_fd, tmp, sizeof(tmp));
                    if (n > 0) continue;
                    if (n < 0 && errno == EINTR) continue;
                    if (n == 0) {
                        close(e->out_fd);
                        e->out_fd = -1;
                    }
                    break;
                }
            }
            pid_t r;
            do {
                r = waitpid(e->pid, &status, WNOHANG);
            } while (r < 0 && errno == EINTR);
            if (r == e->pid) {
                record_status(e, status);
                e->pid = -1;
                reaped = true;
                break;
            }
            if (now_ms() >= deadline) break;
            sleep_ms(2);
        }
        if (!reaped && e->pid > 0) {
            kill(e->pid, SIGTERM);
            int64_t term_deadline = now_ms() + 300;
            for (;;) {
                pid_t r;
                do {
                    r = waitpid(e->pid, &status, WNOHANG);
                } while (r < 0 && errno == EINTR);
                if (r == e->pid) {
                    record_status(e, status);
                    e->pid = -1;
                    reaped = true;
                    break;
                }
                if (now_ms() >= term_deadline) break;
                sleep_ms(2);
            }
        }
        if (!reaped && e->pid > 0) {
            kill(e->pid, SIGKILL);
            int status2 = 0;
            pid_t r;
            do {
                r = waitpid(e->pid, &status2, 0);
            } while (r < 0 && errno == EINTR);
            if (r == e->pid) {
                record_status(e, status2);
                e->pid = -1;
            }
        }
    }
    if (e->out_fd >= 0) {
        close(e->out_fd);
        e->out_fd = -1;
    }
    e->alive = false;
    e->eof = true;
    e->buf_len = 0;
}

void gui_engine_shutdown(GuiEngine *e, int grace_ms) {
    if (!e) return;
    finish_engine(e, true, grace_ms);
}

void gui_engine_kill(GuiEngine *e) {
    if (!e) return;
    finish_engine(e, false, 0);
}

void gui_engine_exit_text(const GuiEngine *e, char *out, size_t outsz) {
    if (e->have_status) {
        if (e->term_sig > 0) {
            snprintf(out, outsz, "engine terminated by signal %d", e->term_sig);
        } else {
            snprintf(out, outsz, "engine exited with status %d", e->exit_code);
        }
    } else {
        snprintf(out, outsz, "engine closed its output");
    }
}
