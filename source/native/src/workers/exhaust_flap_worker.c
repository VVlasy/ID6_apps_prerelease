#define _POSIX_C_SOURCE 200809L
#include "gauge_core.h"
#include "diagnostic_lease.h"
#include "gauge_coexistence.h"
#include "diag_link.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* Exhaust flap worker with a hold.
 *
 * One press sends the flap request exactly as before and prints the same result line, so the plugin
 * and its tiles are unchanged. The DME treats 2F 60FD as a short-term override and releases it after
 * roughly 20 s on its own. For open and closed, this worker therefore leaves a detached child behind
 * that re-sends the same request every HOLD_PERIOD_MS, until: auto is pressed (the new worker signals
 * it and removes the hold file), another hold replaces it, the link stays unavailable for
 * HOLD_FAIL_EXIT cycles (ignition off, cable out), or HOLD_MAX_MS passes. A held "closed" is handed
 * back to the DME while engine speed is above RPM_GUARD_ON, and resumes below RPM_GUARD_OFF; with no
 * engine speed reading for RPM_MISSING_CYCLES cycles it is also handed back, as the iDrive 7 port does.
 * The hold state is a single line in /dev/shmem, gone on reboot.
 *
 * The hold child is forked before the first request, while this process still has one thread: the MOST
 * tunnel's DSI library starts a thread that is never stopped, and QNX 6.5 refuses fork() in a
 * multithreaded process (ENOSYS). It waits on a pipe for the verdict and exits on EOF. The child itself
 * never opens a link: the tunnel cannot be reopened within one process, so each cycle runs this
 * executable again as a one-shot (--cycle), which reaches the DME over ENET or MOST exactly as a press
 * does, and reads its single result line. */

enum { HOLD_PERIOD_MS = 8000, HOLD_MIN_PERIOD_MS = 1000, HOLD_MAX_MS = 3*60*60*1000,
       HOLD_FAIL_EXIT = 6, RPM_GUARD_ON = 4000, RPM_GUARD_OFF = 3500, RPM_MISSING_CYCLES = 2,
       CYCLE_MAX_MS = 20000,
       HOLD_LINGER_PERIOD_MS = 30000, HOLD_LINGER_MAX_MS = 30*60*1000 };   /* --linger: its pace and the most it may be */   /* hard bound on one --cycle run; its own timeouts end it sooner */

/* What a hold needs to run its cycles. host and self point into argv, which the child keeps. */
struct hold_cfg { const char *self; const char *host; unsigned port; int transport; unsigned mode; unsigned period_ms;
                  unsigned linger_ms; };
#ifdef __QNX__
static const char kHoldFile[] = "/dev/shmem/idd-exhaust-hold";
#else
static const char kHoldFile[] = "/tmp/idd-exhaust-hold";   /* host tests */
#endif

static const unsigned char requests[][6] = {
    {0x2f, 0x60, 0xfd, 0},
    {0x2f, 0x60, 0xfd, 3, 0x14, 0xfe},
    {0x2f, 0x60, 0xfd, 3, 0x23, 0x28}
};
/* Stock S55 DME, from ISTA's flap actuator test on an F87 M2 Competition: shortTermAdjustment
 * takes four data bytes and the two-byte form above gets NRC 13. 1999 opens and E666 closes
 * (checked by ear); 0A FF is sent exactly as ISTA sends it. Used only after an NRC 13. */
static const unsigned char s55[][8] = {
    {0x2f, 0x60, 0xfd, 3, 0x19, 0x99, 0x0a, 0xff},
    {0x2f, 0x60, 0xfd, 3, 0xe6, 0x66, 0x0a, 0xff}
};
static const char *labels[] = {"Exhaust auto", "Exhaust open", "Exhaust closed"};
static const unsigned char prefix[] = {0x6f, 0x60, 0xfd};

static unsigned number(const char *s, unsigned lo, unsigned hi) {
    char *end; unsigned long n = strtoul(s, &end, 10);
    if (!*s || *end || n < lo || n > hi) { fprintf(stderr, "Invalid number: %s\n", s); exit(2); }
    return (unsigned)n;
}

/* The result is out: end the plugin's pipe now, before the link's bounded close. */
static void result_done(void) {
    int null;
    fflush(stdout);
    null = open("/dev/null", O_WRONLY);
    if (null >= 0) { dup2(null, 1); close(null); }
}

/* 1 confirmed, 0 refused (*negative set), -1 no reply. *form: 0 unknown, 1 MG1 two-byte, 2 S55 four-byte;
 * a confirmed send records the form that worked so a hold does not collect an NRC 13 every cycle. */
/* The last positive reply to a flap request, for --raw. */
static unsigned char g_reply[64];
static int g_reply_n;

static int send_flap(struct diag_link *link, unsigned mode, int *form, unsigned *negative) {
    unsigned char *reply = g_reply;
    int n;
    g_reply_n = 0;
    *negative = 0;
    if (mode == 0) {
        n = diag_link_request(link, 0x12, requests[0], 4u, prefix, sizeof prefix, reply, sizeof g_reply, 1600, negative);
        if (n >= 3) g_reply_n = n;
        return n >= 3 ? 1 : n == -2 ? 0 : -1;
    }
    if (*form != 2) {
        n = diag_link_request(link, 0x12, requests[mode], 6u, prefix, sizeof prefix, reply, sizeof g_reply, 1600, negative);
        if (n >= 3) { g_reply_n = n; *form = 1; return 1; }
        if (n == -2 && *negative == 0x13) {   /* only a length refusal means "try the S55 form" */
            n = diag_link_request(link, 0x12, s55[mode - 1], 8u, prefix, sizeof prefix, reply, sizeof g_reply, 1600, negative);
            if (n >= 3) { g_reply_n = n; *form = 2; return 1; }
        }
        return n == -2 ? 0 : -1;
    }
    n = diag_link_request(link, 0x12, s55[mode - 1], 8u, prefix, sizeof prefix, reply, sizeof g_reply, 1600, negative);
    if (n >= 3) { g_reply_n = n; return 1; }
    if (n == -2 && *negative == 0x13) {   /* the S55 form stopped working: fall back to the MG1 form once */
        n = diag_link_request(link, 0x12, requests[mode], 6u, prefix, sizeof prefix, reply, sizeof g_reply, 1600, negative);
        if (n >= 3) { g_reply_n = n; *form = 1; return 1; }
        return n == -2 ? 0 : -1;
    }
    return -1;
}

/* Standard OBD engine speed, or -1 when unavailable. */
static int read_rpm(struct diag_link *link) {
    const unsigned char req[] = {0x01, 0x0c}, ok[] = {0x41, 0x0c};
    unsigned char reply[16];
    unsigned negative;
    int n = diag_link_request(link, 0x12, req, sizeof req, ok, sizeof ok, reply, sizeof reply, 500, &negative);
    if (n != 4) return -1;
    return (int)((((unsigned)reply[2] << 8) | reply[3]) / 4u);
}

/* Hold file: one line, written in one call. rename() is not available on /dev/shmem. */
static void write_hold(unsigned mode, pid_t pid, int form, unsigned cycles, unsigned period_ms, const char *last) {
    char line[200];
    int fd = open(kHoldFile, O_WRONLY | O_CREAT | O_TRUNC, 0644), n;
    if (fd < 0) return;
    n = snprintf(line, sizeof line, "mode=%u pid=%ld form=%d cycles=%u period_ms=%u last=%s\n",
                 mode, (long)pid, form, cycles, period_ms, last);
    if (n > 0) { ssize_t w = write(fd, line, (size_t)n); (void)w; }
    close(fd);
}
static int read_hold(unsigned *mode, pid_t *pid) {
    char line[200];
    long p = 0;
    int fd = open(kHoldFile, O_RDONLY), n;
    if (fd < 0) return 0;
    n = (int)read(fd, line, sizeof line - 1);
    close(fd);
    if (n <= 0) return 0;
    line[n] = 0;
    if (sscanf(line, "mode=%u pid=%ld", mode, &p) != 2) return 0;
    *pid = (pid_t)p;
    return 1;
}
/* Stop a hold left by an earlier press. The new request follows, so no release is sent here. */
static void stop_existing_hold(void) {
    unsigned mode;
    pid_t pid;
    if (read_hold(&mode, &pid) && pid > 0 && pid != getpid()) kill(pid, SIGTERM);
    unlink(kHoldFile);
}
/* The hold line is this process's own, or there is none. A hold that was replaced while it was in the
 * middle of a request must not write over its successor's line on the way out. */
static int hold_line_free_or_mine(void) {
    unsigned mode;
    pid_t pid;
    return !read_hold(&mode, &pid) || pid == getpid();
}

static void hold_pause(unsigned ms) {
    uint64_t until = bd_mono_ms() + ms, now;
    while (diag_running && (now = bd_mono_ms()) < until) poll(0, 0, (int)(until - now));
}

/* One hold cycle: run this executable as a one-shot (--cycle) and read its line
 *   rpm=<n|-1> form=<f> sent=<mode> result=<text>
 * 1 when the DME confirmed. *form follows the form that worked; *rpm is -1 without a reading. */
static int run_cycle(const struct hold_cfg *hc, unsigned want, int *form, int *rpm, unsigned *sent,
                     char *result, size_t cap) {
    const char *args[16];
    char want_s[12], form_s[12], port_s[12], buf[256];
    int n = 0, out[2], status = 0, rc;
    size_t used = 0;
    pid_t pid;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    sigset_t all, none;
    uint64_t deadline;
    const char *p;
    *rpm = -1; *sent = want; result[0] = 0;
    snprintf(want_s, sizeof want_s, "%u", want);
    snprintf(form_s, sizeof form_s, "%d", *form);
    snprintf(port_s, sizeof port_s, "%u", hc->port);
    args[n++] = hc->self; args[n++] = "--cycle";
    if (hc->mode == 2) args[n++] = "--guard";
    args[n++] = "--flap"; args[n++] = want_s;
    args[n++] = "--form"; args[n++] = form_s;
    if (hc->host) { args[n++] = "--host"; args[n++] = hc->host; args[n++] = "--port"; args[n++] = port_s; }
    if (hc->transport == DIAG_HSFZ) { args[n++] = "--transport"; args[n++] = "hsfz"; }
    else if (hc->transport == DIAG_MOST) { args[n++] = "--transport"; args[n++] = "most"; }
    args[n] = 0;
    if (pipe(out) < 0) { snprintf(result, cap, "no pipe"); return 0; }
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, out[0]);
    posix_spawn_file_actions_addclose(&fa, out[1]);
    sigfillset(&all); sigemptyset(&none);
    posix_spawnattr_setsigdefault(&at, &all);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    rc = posix_spawn(&pid, hc->self, &fa, &at, (char *const *)args, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(out[1]);
    if (rc != 0) { close(out[0]); snprintf(result, cap, "cannot start %s", hc->self); return 0; }
    deadline = bd_mono_ms() + CYCLE_MAX_MS;
    for (;;) {
        struct pollfd pf;
        uint64_t now = bd_mono_ms();
        ssize_t r;
        if (now >= deadline || !diag_running) { kill(pid, SIGTERM); break; }
        pf.fd = out[0]; pf.events = POLLIN; pf.revents = 0;
        if (poll(&pf, 1, (int)(deadline - now)) <= 0) continue;   /* EINTR: re-check diag_running */
        r = read(out[0], buf + used, sizeof buf - 1 - used);
        if (r > 0) { used += (size_t)r; if (used >= sizeof buf - 1) break; }
        else if (r == 0 || errno != EINTR) break;
    }
    close(out[0]);
    waitpid(pid, &status, 0);
    buf[used] = 0;
    if ((p = strstr(buf, "rpm=")) != 0) *rpm = atoi(p + 4);
    if ((p = strstr(buf, "form=")) != 0) { int f = atoi(p + 5); if (f >= 0 && f <= 2) *form = f; }
    if ((p = strstr(buf, "sent=")) != 0) { int m = atoi(p + 5); if (m >= 0 && m <= 2) *sent = (unsigned)m; }
    if ((p = strstr(buf, "result=")) != 0) {
        size_t len = strcspn(p + 7, "\r\n");
        if (len >= cap) len = cap - 1;
        memcpy(result, p + 7, len);
        result[len] = 0;
    } else snprintf(result, cap, used ? "unexpected output" : "no output");
    return !strncmp(result, "Confirmed:", 10);
}

/* The detached hold. Returns when the hold ends; the caller exits. */
static void hold_loop(const struct hold_cfg *hc, int form) {
    uint64_t started = bd_mono_ms(), last_ok = started;
    /* --linger: after HOLD_FAIL_EXIT failed cycles the hold does not end at once but keeps asking at a slow pace until
     * linger_ms have passed since the last confirmed cycle, so a short stop (ignition off, the head unit still awake)
     * gets the flap back when the engine control unit answers again. Bounded: asking for ever could keep the car's
     * network awake. */
    const unsigned slow_ms = hc->period_ms * 4u < HOLD_LINGER_PERIOD_MS ? hc->period_ms * 4u : HOLD_LINGER_PERIOD_MS;
    unsigned fails = 0, cycles = 0, rpm_missing = 0, mode = hc->mode;
    int guard = 0;
    char last[96] = "started", result[80];
    if (hold_line_free_or_mine()) write_hold(mode, getpid(), form, 0, hc->period_ms, last);
    while (diag_running) {
        unsigned fmode, want = mode, sent;
        pid_t fpid;
        int ok, rpm;
        hold_pause(fails >= HOLD_FAIL_EXIT ? slow_ms : hc->period_ms);
        if (!diag_running || bd_mono_ms() - started > (uint64_t)HOLD_MAX_MS) break;
        if (!read_hold(&fmode, &fpid) || fpid != getpid() || fmode != mode) return;  /* replaced or released */
        if (mode == 2 && (guard || rpm_missing >= RPM_MISSING_CYCLES)) want = 0;
        ok = run_cycle(hc, want, &form, &rpm, &sent, result, sizeof result);
        if (mode == 2) {
            if (rpm < 0) ++rpm_missing;
            else {
                rpm_missing = 0;
                if (rpm >= RPM_GUARD_ON) guard = 1;
                else if (rpm <= RPM_GUARD_OFF) guard = 0;
            }
        }
        snprintf(last, sizeof last, "%s%s rpm=%d", result, sent != mode ? " (rpm guard)" : "", rpm);
        fails = ok ? 0 : fails + 1;
        if (ok) last_ok = bd_mono_ms();
        ++cycles;
        if (hold_line_free_or_mine()) write_hold(mode, getpid(), form, cycles, hc->period_ms, last);
        if (fails >= HOLD_FAIL_EXIT && bd_mono_ms() - last_ok >= (uint64_t)hc->linger_ms) break;
    }
    /* Ending on our own terms: remove the hold line if it is still ours. */
    {
        unsigned fmode;
        pid_t fpid;
        if (read_hold(&fmode, &fpid) && fpid == getpid()) unlink(kHoldFile);
    }
}

/* The verdict handed to the hold child once the DME has confirmed: the form that worked. */
struct hold_go { unsigned magic; int form; };
enum { HOLD_GO_MAGIC = 0x484f4c44u };

/* Fork the hold child now, before any request. The plugin reaps its direct child and reads the pipe to
 * EOF, so the child leaves the plugin's session and file descriptors at once, then waits for the verdict.
 * Returns the verdict pipe's write end in the parent (and the child's pid), -1 when no child could be
 * made; the child itself never returns. */
static int prefork_hold(const struct hold_cfg *hc, pid_t *child) {
    int channel[2];
    pid_t pid;
    struct hold_go go;
    size_t have = 0;
    if (pipe(channel) < 0) return -1;
    fflush(stdout);
    pid = fork();
    if (pid < 0) { close(channel[0]); close(channel[1]); return -1; }
    if (pid > 0) { close(channel[0]); *child = pid; return channel[1]; }
    close(channel[1]);
    setsid();
    signal(SIGHUP, SIG_IGN);
    {
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0); dup2(null, 1);
#ifndef HOLD_KEEP_STDERR   /* host debugging only: see the child's messages */
            dup2(null, 2);
#endif
            if (null > 2) close(null);
        }
    }
    while (have < sizeof go && diag_running) {
        ssize_t n = read(channel[0], (char *)&go + have, sizeof go - have);
        if (n > 0) have += (size_t)n;
        else if (n == 0 || errno != EINTR) break;
    }
    close(channel[0]);
    if (have == sizeof go && go.magic == HOLD_GO_MAGIC && diag_running && go.form >= 0 && go.form <= 2)
        hold_loop(hc, go.form);
    _exit(0);
}

/* This executable's path for the hold's cycles: argv[0] as the plugin gives it (absolute). A bare name
 * cannot be run again safely, so such a press gets no hold. */
static const char *self_path(const char *argv0, char *buf, size_t cap) {
    if (!argv0 || !strchr(argv0, '/')) return 0;
    if (argv0[0] == '/') return argv0;
    if (!getcwd(buf, cap) || strlen(buf) + strlen(argv0) + 2 > cap) return 0;
    strcat(buf, "/");
    strcat(buf, argv0);
    return buf;
}

int main(int argc, char **argv) {
    const char *host = 0, *self, *text;
    unsigned port = 6801, mode = 3, want, negative = 0, period_ms = HOLD_PERIOD_MS, linger_ms = 0;
    int i, transport = DIAG_AUTO, once = 0, cycle = 0, guard = 0, form = 0, result = -1, rpm = -1, hold_fd = -1, readback = 0, raw = 0;
    pid_t hold_pid = -1;
    char selfbuf[512], line[160];
    struct diag_link link;
    struct diag_link_cfg cfg;
    struct hold_cfg hc;

    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--host") && i+1 < argc && !host) host = argv[++i];
        else if (!strcmp(argv[i], "--port") && i+1 < argc) port = number(argv[++i], 1, 65535);
        else if (!strcmp(argv[i], "--flap") && i+1 < argc && mode == 3) mode = number(argv[++i], 0, 2);
        else if (!strcmp(argv[i], "--once")) once = 1;                       /* no hold: the upstream behaviour */
        else if (!strcmp(argv[i], "--period") && i+1 < argc) period_ms = number(argv[++i], HOLD_MIN_PERIOD_MS, 600000);
        else if (!strcmp(argv[i], "--linger") && i+1 < argc) linger_ms = number(argv[++i], 0, HOLD_LINGER_MAX_MS);
        else if (!strcmp(argv[i], "--cycle")) cycle = once = 1;              /* one hold cycle: one line, no hold */
        else if (!strcmp(argv[i], "--guard")) guard = 1;                     /* with --cycle: auto above RPM_GUARD_ON */
        else if (!strcmp(argv[i], "--form") && i+1 < argc) form = (int)number(argv[++i], 0, 2);
        else if (!strcmp(argv[i], "--read")) readback = 1;                   /* print 22 60FD as the DME answers it */
        else if (!strcmp(argv[i], "--raw")) raw = 1;                         /* also print the DME's reply bytes */
        else if (!strcmp(argv[i], "--transport") && i+1 < argc && !strcmp(argv[i+1], "hsfz")) {
            transport = DIAG_HSFZ; ++i;
        } else if (!strcmp(argv[i], "--transport") && i+1 < argc && !strcmp(argv[i+1], "most")) {
            transport = DIAG_MOST; ++i;
        } else return 2;
    }
    if (readback) mode = 0;   /* no request is sent; --flap is not needed */
    if (mode == 3 || (!host && transport == DIAG_HSFZ)) return 2;
    want = mode;
    diag_link_signals();
    memset(&cfg, 0, sizeof cfg);
    cfg.host = host;
    cfg.port = port;
    cfg.transport = transport;
    cfg.kind = DIAG_ONESHOT;
    cfg.dsi_name = "exhaustflap";

    if (readback) {
        /* A read-back probe: what does 22 60FD say right now? Leaves any hold alone. */
        const unsigned char req[] = {0x22, 0x60, 0xfd}, ok[] = {0x62, 0x60, 0xfd};
        unsigned char reply[64];
        int n;
        diag_link_init(&link, &cfg);
        if (!diag_link_reserve_oneshot(&link)) { puts("Diagnostics busy. Wait a moment and try again."); return 0; }
        if (!diag_link_up(&link)) puts("Diagnostic gateway unavailable");
        else {
            n = diag_link_request(&link, 0x12, req, sizeof req, ok, sizeof ok, reply, sizeof reply, 1600, &negative);
            if (n >= 3) {
                printf("read 60FD:");
                for (i = 0; i < n; ++i) printf(" %02X", reply[i]);
                putchar('\n');
            } else if (n == -2) printf("read 60FD refused by DME (NRC %02X)\n", negative);
            else puts("read 60FD: no DME reply");
        }
        result_done();
        diag_link_close(&link);
        return 0;
    }
    if (!cycle) {
        /* Any press ends the previous hold first, so the request below is the only one in flight. */
        stop_existing_hold();
        self = self_path(argv[0], selfbuf, sizeof selfbuf);
        if (mode != 0 && !once) {
            if (!self) fputs("hold not possible: run with a path\n", stderr);
            else {
                memset(&hc, 0, sizeof hc);
                hc.self = self; hc.host = host; hc.port = port; hc.transport = transport;
                hc.mode = mode; hc.period_ms = period_ms; hc.linger_ms = linger_ms;
                /* The hold child must exist before the link is opened: a MOST tunnel leaves a thread behind. */
                hold_fd = prefork_hold(&hc, &hold_pid);
            }
        }
    }

    diag_link_init(&link, &cfg);
    if (!diag_link_reserve_oneshot(&link)) text = "Diagnostics busy. Wait a moment and try again.";
    else if (diag_link_up(&link)) {
        if (cycle && guard) {
            rpm = read_rpm(&link);
            if (rpm >= RPM_GUARD_ON) want = 0;
        }
        result = send_flap(&link, want, &form, &negative);
        if (result == 1) snprintf(line, sizeof line, "Confirmed: %s", labels[want]);
        else if (result == 0) snprintf(line, sizeof line, "%s refused by DME (NRC %02X)", labels[want], negative);
        else snprintf(line, sizeof line, "%s: no DME reply", labels[want]);
        text = line;
    } else text = "Diagnostic gateway unavailable";
    if (cycle) printf("rpm=%d form=%d sent=%u result=%s\n", rpm, form, want, text);
    else puts(text);
    if (raw && g_reply_n > 0) {
        printf("reply:");
        for (i = 0; i < g_reply_n; ++i) printf(" %02X", g_reply[i]);
        putchar('\n');
    }
    result_done();
    diag_link_close(&link);

    if (hold_fd >= 0) {
        if (result == 1 && diag_running) {
            struct hold_go go;
            go.magic = HOLD_GO_MAGIC; go.form = form;
            /* The line carries the child's pid before this process is gone, so an immediate next press
             * finds the hold to stop. */
            write_hold(mode, hold_pid, form, 0, period_ms, "starting");
            if (write(hold_fd, &go, sizeof go) != (ssize_t)sizeof go) unlink(kHoldFile);
        }
        close(hold_fd);   /* EOF: a child that got no verdict exits */
    }
    return 0;
}
