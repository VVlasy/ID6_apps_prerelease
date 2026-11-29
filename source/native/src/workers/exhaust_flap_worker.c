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
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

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
 * The hold state is a single line in /dev/shmem, gone on reboot. */

enum { HOLD_PERIOD_MS = 8000, HOLD_MIN_PERIOD_MS = 1000, HOLD_MAX_MS = 3*60*60*1000,
       HOLD_FAIL_EXIT = 6, RPM_GUARD_ON = 4000, RPM_GUARD_OFF = 3500, RPM_MISSING_CYCLES = 2 };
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
static int send_flap(struct diag_link *link, unsigned mode, int *form, unsigned *negative) {
    unsigned char reply[64];
    int n;
    *negative = 0;
    if (mode == 0) {
        n = diag_link_request(link, 0x12, requests[0], 4u, prefix, sizeof prefix, reply, sizeof reply, 1600, negative);
        return n >= 3 ? 1 : n == -2 ? 0 : -1;
    }
    if (*form != 2) {
        n = diag_link_request(link, 0x12, requests[mode], 6u, prefix, sizeof prefix, reply, sizeof reply, 1600, negative);
        if (n >= 3) { *form = 1; return 1; }
        if (n == -2 && *negative == 0x13) {   /* only a length refusal means "try the S55 form" */
            n = diag_link_request(link, 0x12, s55[mode - 1], 8u, prefix, sizeof prefix, reply, sizeof reply, 1600, negative);
            if (n >= 3) { *form = 2; return 1; }
        }
        return n == -2 ? 0 : -1;
    }
    n = diag_link_request(link, 0x12, s55[mode - 1], 8u, prefix, sizeof prefix, reply, sizeof reply, 1600, negative);
    if (n >= 3) return 1;
    if (n == -2 && *negative == 0x13) {   /* the S55 form stopped working: fall back to the MG1 form once */
        n = diag_link_request(link, 0x12, requests[mode], 6u, prefix, sizeof prefix, reply, sizeof reply, 1600, negative);
        if (n >= 3) { *form = 1; return 1; }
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
static void write_hold(unsigned mode, pid_t pid, int form, unsigned cycles, const char *last) {
    char line[200];
    int fd = open(kHoldFile, O_WRONLY | O_CREAT | O_TRUNC, 0644), n;
    if (fd < 0) return;
    n = snprintf(line, sizeof line, "mode=%u pid=%ld form=%d cycles=%u period_ms=%u last=%s\n",
                 mode, (long)pid, form, cycles, (unsigned)HOLD_PERIOD_MS, last);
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

static void hold_pause(unsigned ms) {
    uint64_t until = bd_mono_ms() + ms, now;
    while (diag_running && (now = bd_mono_ms()) < until) poll(0, 0, (int)(until - now));
}

/* The detached hold. Returns when the hold ends; the caller exits. */
static void hold_loop(const struct diag_link_cfg *cfg, unsigned mode, int form, unsigned period_ms) {
    uint64_t started = bd_mono_ms();
    unsigned fails = 0, cycles = 0, rpm_missing = 0;
    int guard = 0;
    char last[96] = "started";
    write_hold(mode, getpid(), form, 0, last);
    while (diag_running) {
        unsigned fmode;
        pid_t fpid;
        struct diag_link link;
        int ok = 0;
        hold_pause(period_ms);
        if (!diag_running || bd_mono_ms() - started > (uint64_t)HOLD_MAX_MS) break;
        if (!read_hold(&fmode, &fpid) || fpid != getpid() || fmode != mode) return;  /* replaced or released */
        diag_link_init(&link, cfg);
        if (diag_link_reserve_oneshot(&link) && diag_link_up(&link)) {
            unsigned want = mode, negative;
            int rpm = -1, r;
            if (mode == 2) {
                rpm = read_rpm(&link);
                if (rpm < 0) { if (++rpm_missing >= RPM_MISSING_CYCLES) want = 0; }
                else {
                    rpm_missing = 0;
                    if (rpm >= RPM_GUARD_ON) guard = 1;
                    else if (rpm <= RPM_GUARD_OFF) guard = 0;
                    if (guard) want = 0;
                }
            }
            r = send_flap(&link, want, &form, &negative);
            ok = r == 1;
            if (r == 1) snprintf(last, sizeof last, "sent %s rpm=%d", want == mode ? labels[mode] : "auto (rpm guard)", rpm);
            else if (r == 0) snprintf(last, sizeof last, "refused NRC %02X", negative);
            else snprintf(last, sizeof last, "no reply");
        } else snprintf(last, sizeof last, "link unavailable");
        diag_link_close(&link);
        fails = ok ? 0 : fails + 1;
        ++cycles;
        write_hold(mode, getpid(), form, cycles, last);
        if (fails >= HOLD_FAIL_EXIT) break;
    }
    /* Ending on our own terms: remove the hold line if it is still ours. */
    {
        unsigned fmode;
        pid_t fpid;
        if (read_hold(&fmode, &fpid) && fpid == getpid()) unlink(kHoldFile);
    }
}

/* Detach the hold from the plugin: the plugin reaps its direct child and reads the pipe to EOF, so the
 * child that stays must not keep either. 1 in the parent, 0 in the detached child, -1 when fork failed. */
static int detach(void) {
    pid_t pid;
    fflush(stdout);
    pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) return 1;
    setsid();
    signal(SIGHUP, SIG_IGN);
    {
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); if (null > 2) close(null); }
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *host = 0;
    unsigned port = 6801, mode = 3, negative = 0, period_ms = HOLD_PERIOD_MS;
    int i, transport = DIAG_AUTO, once = 0, form = 0, result = -1;
    struct diag_link link;
    struct diag_link_cfg cfg;

    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--host") && i+1 < argc && !host) host = argv[++i];
        else if (!strcmp(argv[i], "--port") && i+1 < argc) port = number(argv[++i], 1, 65535);
        else if (!strcmp(argv[i], "--flap") && i+1 < argc && mode == 3) mode = number(argv[++i], 0, 2);
        else if (!strcmp(argv[i], "--once")) once = 1;                       /* no hold: the upstream behaviour */
        else if (!strcmp(argv[i], "--period") && i+1 < argc) period_ms = number(argv[++i], HOLD_MIN_PERIOD_MS, 600000);
        else if (!strcmp(argv[i], "--transport") && i+1 < argc && !strcmp(argv[i+1], "hsfz")) {
            transport = DIAG_HSFZ; ++i;
        } else if (!strcmp(argv[i], "--transport") && i+1 < argc && !strcmp(argv[i+1], "most")) {
            transport = DIAG_MOST; ++i;
        } else return 2;
    }
    if (mode == 3 || (!host && transport == DIAG_HSFZ)) return 2;
    diag_link_signals();
    memset(&cfg, 0, sizeof cfg);
    cfg.host = host;
    cfg.port = port;
    cfg.transport = transport;
    cfg.kind = DIAG_ONESHOT;
    cfg.dsi_name = "exhaustflap";

    /* Any press ends the previous hold first, so the request below is the only one in flight. */
    stop_existing_hold();

    diag_link_init(&link, &cfg);
    if (!diag_link_reserve_oneshot(&link)) {
        puts("Diagnostics busy. Wait a moment and try again.");
        return 0;
    }
    if (diag_link_up(&link)) {
        result = send_flap(&link, mode, &form, &negative);
        if (result == 1) printf("Confirmed: %s\n", labels[mode]);
        else if (result == 0) printf("%s refused by DME (NRC %02X)\n", labels[mode], negative);
        else printf("%s: no DME reply\n", labels[mode]);
    } else puts("Diagnostic gateway unavailable");
    result_done();
    /* The MOST tunnel runs a thread; close the link before any fork. */
    diag_link_close(&link);

    if (mode != 0 && result == 1 && !once && diag_running) {
        int role = detach();
        if (role == 0) {
            hold_loop(&cfg, mode, form, period_ms);
            _exit(0);
        }
    }
    return 0;
}
