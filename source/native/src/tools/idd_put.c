/* idd-put: receive several files over one ssh session and install them safely.
 *
 * stdin carries records, each a text header line followed by exactly <size> raw bytes:
 *     F <octal mode> <size> <sha256 hex> <absolute path>\n<size bytes>
 * and ends with "E\n". Each file is written to <path>.new, its SHA-256 compared with the header's, then chmod'ed
 * and renamed over <path> (a file the HMI has open, such as a running plugin library, can be replaced this way but
 * not rewritten). One line per file on stdout: "OK <path>" or "BAD <path> <reason>". Exit 0 when every file is OK.
 * An optional argument names a file to read instead of stdin (for tests).
 *
 * idd-put --send <path>...: the other direction. Every regular file under each path (a folder is walked, links to
 * folders are not followed) goes to stdout as the same record, "F <octal mode> <size> <sha256 hex> <path>\n<bytes>";
 * a file that cannot be read gives "X <path> <reason>\n"; the stream ends with "E <files> <unreadable>\n". */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- SHA-256 (FIPS 180-4) ---------------------------------------------------------------------------------- */
typedef struct { uint32_t h[8]; uint64_t len; unsigned char buf[64]; size_t n; } sha256;
static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,
    0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,
    0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,
    0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,
    0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
    0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void block(sha256 *s, const unsigned char *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;
    for (i = 0; i < 16; ++i) w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    for (i = 16; i < 64; ++i)
        w[i] = (ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10)) + w[i-7] + (ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3)) + w[i-16];
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0; i < 64; ++i) {
        t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}
static void sha_init(sha256 *s) {
    static const uint32_t iv[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(s->h, iv, sizeof iv); s->len = 0; s->n = 0;
}
static void sha_add(sha256 *s, const unsigned char *p, size_t n) {
    s->len += n;
    while (n) {
        size_t take = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, take); s->n += take; p += take; n -= take;
        if (s->n == 64) { block(s, s->buf); s->n = 0; }
    }
}
static void sha_hex(sha256 *s, char out[65]) {
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80, z = 0, lenb[8];
    int i;
    sha_add(s, &pad, 1);
    while (s->n != 56) sha_add(s, &z, 1);
    for (i = 0; i < 8; ++i) lenb[i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_add(s, lenb, 8);
    for (i = 0; i < 8; ++i) sprintf(out + 8 * i, "%08x", (unsigned)s->h[i]);
    out[64] = 0;
}

/* ---- sending ---------------------------------------------------------------------------------------------------- */
/* Hash pass first (the header carries the checksum), then the bytes. A read that fails in the second pass is padded to
   the announced length, so the stream stays in step and the checksum shows the damage on the other side. */
static int send_file(const char *path, mode_t mode) {
    unsigned char buf[16384];
    unsigned long long total = 0, left;
    char hex[65];
    size_t n;
    sha256 s;
    FILE *f = fopen(path, "rb");
    if (!f) { printf("X %s %s\n", path, strerror(errno)); return 1; }
    sha_init(&s);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) { sha_add(&s, buf, n); total += n; }
    if (ferror(f)) { fclose(f); printf("X %s read error\n", path); return 1; }
    sha_hex(&s, hex);
    rewind(f);
    printf("F %o %llu %s %s\n", (unsigned)(mode & 07777), total, hex, path);
    for (left = total; left; left -= n) {
        size_t want = left < sizeof buf ? (size_t)left : sizeof buf;
        n = fread(buf, 1, want, f);
        if (n == 0) { memset(buf, 0, want); n = want; }
        fwrite(buf, 1, n, stdout);
    }
    fclose(f);
    return 0;
}

static void walk(const char *path, int *files, int *bad) {
    struct stat st;
    if (lstat(path, &st) != 0) { printf("X %s %s\n", path, strerror(errno)); ++*bad; return; }
    if (S_ISLNK(st.st_mode) && (stat(path, &st) != 0 || S_ISDIR(st.st_mode))) return;   /* send linked files only */
    if (S_ISDIR(st.st_mode)) {
        char child[1024];
        struct dirent *e;
        DIR *d = opendir(path);
        if (!d) { printf("X %s %s\n", path, strerror(errno)); ++*bad; return; }
        while ((e = readdir(d)) != 0) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if ((size_t)snprintf(child, sizeof child, "%s/%s", path, e->d_name) >= sizeof child) {
                printf("X %s/%s path too long\n", path, e->d_name); ++*bad; continue;
            }
            walk(child, files, bad);
        }
        closedir(d);
    } else if (S_ISREG(st.st_mode)) {
        ++*files;
        *bad += send_file(path, st.st_mode);
    }
}

/* ---- the stream ----------------------------------------------------------------------------------------------- */
static int read_line(char *line, size_t cap) {
    size_t n = 0;
    int c;
    while ((c = getchar()) != EOF) {
        if (c == '\n') { line[n] = 0; return 1; }
        if (n + 1 < cap) line[n++] = (char)c;
    }
    return 0;
}

int main(int argc, char **argv) {
    char line[1200], path[1024], tmp[1040], want[80], got[65];
    unsigned char buf[16384];
    unsigned mode;
    unsigned long long size, left;
    int bad = 0, files = 0;
    if (argc > 1 && !strcmp(argv[1], "--send")) {
        int i;
        for (i = 2; i < argc; ++i) walk(argv[i], &files, &bad);
        printf("E %d %d\n", files, bad);
        fflush(stdout);
        return bad ? 1 : 0;
    }
    if (argc > 1 && !freopen(argv[1], "rb", stdin)) { printf("BAD - cannot read %s\n", argv[1]); return 2; }   /* tests */
    while (read_line(line, sizeof line)) {
        if (!strcmp(line, "E")) { printf("END %d files, %d bad\n", files, bad); fflush(stdout); return bad ? 1 : 0; }
        if (sscanf(line, "F %o %llu %72s %1023s", &mode, &size, want, path) != 4 || path[0] != '/') {
            printf("BAD - malformed header\n"); fflush(stdout); return 2;
        }
        ++files;
        snprintf(tmp, sizeof tmp, "%s.new", path);
        {
            int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644), failed = fd < 0;
            const char *why = failed ? strerror(errno) : 0;
            sha256 s;
            sha_init(&s);
            for (left = size; left; ) {                    /* always consume the record, even when it cannot be stored */
                size_t chunk = left < sizeof buf ? (size_t)left : sizeof buf, got_n = fread(buf, 1, chunk, stdin);
                if (got_n == 0) { printf("BAD %s stream ended early\n", path); fflush(stdout); if (fd >= 0) close(fd); unlink(tmp); return 2; }
                sha_add(&s, buf, got_n);
                if (!failed) {
                    size_t off = 0;
                    while (off < got_n) {
                        ssize_t w = write(fd, buf + off, got_n - off);
                        if (w < 0) { if (errno == EINTR) continue; failed = 1; why = strerror(errno); break; }
                        off += (size_t)w;
                    }
                }
                left -= got_n;
            }
            sha_hex(&s, got);
            if (fd >= 0 && close(fd) != 0 && !failed) { failed = 1; why = strerror(errno); }
            if (!failed && strcmp(got, want)) { failed = 1; why = "checksum differs"; }
            if (!failed && chmod(tmp, (mode_t)mode) != 0) { failed = 1; why = strerror(errno); }
            if (!failed && rename(tmp, path) != 0) { failed = 1; why = strerror(errno); }
            if (failed) { unlink(tmp); ++bad; printf("BAD %s %s\n", path, why); }
            else printf("OK %s\n", path);
            fflush(stdout);
        }
    }
    printf("BAD - stream ended without E\n");
    return 2;
}
