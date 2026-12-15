/* User database (/etc/passwd, /etc/group, /etc/shadow) and password hashing. */
#include <pwd.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <kitunix.h>

/* ---------------- small file helpers ---------------- */

static char *slurp(const char *path, int *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    int cap = 1024, n = 0, r;
    char *buf = malloc(cap + 1);
    while (buf && (r = read(fd, buf + n, cap - n)) > 0) {
        n += r;
        if (n == cap) { cap *= 2; buf = realloc(buf, cap + 1); }
    }
    close(fd);
    if (!buf) return NULL;
    buf[n] = 0;
    if (len) *len = n;
    return buf;
}

/* Split "a:b:c" in place into at most max fields. */
static int split(char *line, char **f, int max)
{
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < max; p++)
        if (*p == ':') { *p = 0; f[n++] = p + 1; }
    return n;
}

/* ---------------- passwd ---------------- */

static char *pw_buf;
static char *pw_pos;
static struct passwd pw_ent;

void setpwent(void)
{
    free(pw_buf);
    pw_buf = slurp("/etc/passwd", NULL);
    pw_pos = pw_buf;
}

void endpwent(void) { free(pw_buf); pw_buf = pw_pos = NULL; }

struct passwd *getpwent(void)
{
    if (!pw_buf) setpwent();
    while (pw_pos && *pw_pos) {
        char *line = pw_pos;
        char *nl = strchr(line, '\n');
        if (nl) { *nl = 0; pw_pos = nl + 1; } else pw_pos = line + strlen(line);
        if (!*line || *line == '#') continue;
        char *f[7];
        if (split(line, f, 7) < 7) continue;
        pw_ent.pw_name = f[0]; pw_ent.pw_passwd = f[1];
        pw_ent.pw_uid = atoi(f[2]); pw_ent.pw_gid = atoi(f[3]);
        pw_ent.pw_gecos = f[4]; pw_ent.pw_dir = f[5]; pw_ent.pw_shell = f[6];
        return &pw_ent;
    }
    return NULL;
}

struct passwd *getpwnam(const char *name)
{
    struct passwd *p;
    setpwent();
    while ((p = getpwent())) if (!strcmp(p->pw_name, name)) return p;
    return NULL;
}

struct passwd *getpwuid(uid_t uid)
{
    struct passwd *p;
    setpwent();
    while ((p = getpwent())) if (p->pw_uid == uid) return p;
    return NULL;
}

/* ---------------- group ---------------- */

static char *gr_buf, *gr_pos;
static struct group gr_ent;
static char *gr_mem[32];

void setgrent(void)
{
    free(gr_buf);
    gr_buf = slurp("/etc/group", NULL);
    gr_pos = gr_buf;
}

void endgrent(void) { free(gr_buf); gr_buf = gr_pos = NULL; }

struct group *getgrent(void)
{
    if (!gr_buf) setgrent();
    while (gr_pos && *gr_pos) {
        char *line = gr_pos;
        char *nl = strchr(line, '\n');
        if (nl) { *nl = 0; gr_pos = nl + 1; } else gr_pos = line + strlen(line);
        if (!*line || *line == '#') continue;
        char *f[4];
        int n = split(line, f, 4);
        if (n < 3) continue;
        gr_ent.gr_name = f[0]; gr_ent.gr_passwd = f[1]; gr_ent.gr_gid = atoi(f[2]);
        int m = 0;
        if (n == 4 && *f[3]) {
            char *s = f[3];
            while (s && m < 31) {
                gr_mem[m++] = s;
                s = strchr(s, ',');
                if (s) *s++ = 0;
            }
        }
        gr_mem[m] = NULL;
        gr_ent.gr_mem = gr_mem;
        return &gr_ent;
    }
    return NULL;
}

struct group *getgrnam(const char *name)
{
    struct group *g;
    setgrent();
    while ((g = getgrent())) if (!strcmp(g->gr_name, name)) return g;
    return NULL;
}

struct group *getgrgid(gid_t gid)
{
    struct group *g;
    setgrent();
    while ((g = getgrent())) if (g->gr_gid == gid) return g;
    return NULL;
}

/* ---------------- SHA-256 ---------------- */

typedef struct { unsigned h[8]; unsigned char buf[64]; unsigned len, total; } sha_t;

static const unsigned K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(sha_t *c, const unsigned char *p)
{
    unsigned w[64];
    for (int i = 0; i < 16; i++) w[i] = (unsigned)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
    for (int i = 16; i < 64; i++) {
        unsigned s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        unsigned s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    unsigned a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        unsigned t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        unsigned t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha_init(sha_t *c)
{
    static const unsigned iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv);
    c->len = c->total = 0;
}

static void sha_update(sha_t *c, const void *data, unsigned n)
{
    const unsigned char *p = data;
    c->total += n;
    while (n--) {
        c->buf[c->len++] = *p++;
        if (c->len == 64) { sha_block(c, c->buf); c->len = 0; }
    }
}

static void sha_final(sha_t *c, unsigned char out[32])
{
    unsigned bits = c->total * 8;
    unsigned char pad = 0x80;
    sha_update(c, &pad, 1);
    pad = 0;
    while (c->len != 56) sha_update(c, &pad, 1);
    unsigned char lenb[8] = { 0, 0, 0, (unsigned char)(c->total >> 29), bits >> 24, bits >> 16, bits >> 8, bits };
    sha_update(c, lenb, 8);
    for (int i = 0; i < 8; i++) {
        out[4*i] = c->h[i] >> 24; out[4*i+1] = c->h[i] >> 16;
        out[4*i+2] = c->h[i] >> 8; out[4*i+3] = c->h[i];
    }
}

/* ---------------- passwords ---------------- */

#define ROUNDS 2000

char *kx_crypt(const char *password, const char *salt)
{
    static char out[128];
    unsigned char d[32];
    sha_t c;
    sha_init(&c);
    sha_update(&c, salt, strlen(salt));
    sha_update(&c, password, strlen(password));
    sha_final(&c, d);
    for (int i = 0; i < ROUNDS; i++) {   /* key stretching */
        sha_init(&c);
        sha_update(&c, d, 32);
        sha_update(&c, salt, strlen(salt));
        sha_update(&c, password, strlen(password));
        sha_final(&c, d);
    }
    int n = snprintf(out, sizeof out, "$5k$%s$", salt);
    for (int i = 0; i < 32; i++) n += snprintf(out + n, sizeof out - n, "%02x", d[i]);
    return out;
}

char *kx_new_salt(void)
{
    static char salt[17];
    static const char abc[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789./";
    unsigned char r[16];
    int fd = open("/dev/random", O_RDONLY);
    if (fd < 0 || read(fd, r, 16) != 16) for (int i = 0; i < 16; i++) r[i] = (unsigned char)(rand() ^ kx_uptime_ms());
    if (fd >= 0) close(fd);
    for (int i = 0; i < 16; i++) salt[i] = abc[(r[i] ^ (kx_uptime_ms() >> (i & 7))) & 63];
    salt[16] = 0;
    return salt;
}

/* Copies the shadow hash for user into out; returns 1 found, 0 missing, -1 error. */
static int shadow_hash(const char *user, char *out, int n)
{
    char *buf = slurp("/etc/shadow", NULL);
    if (!buf) return -1;
    int found = 0;
    size_t ul = strlen(user);
    for (char *line = buf; line && *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strncmp(line, user, ul) && line[ul] == ':') {
            char *h = line + ul + 1;
            char *end = strchr(h, ':');
            if (end) *end = 0;
            strncpy(out, h, n - 1);
            out[n - 1] = 0;
            found = 1;
            break;
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    return found;
}

int kx_password_empty(const char *user)
{
    char h[160];
    return shadow_hash(user, h, sizeof h) == 1 && h[0] == 0;
}

int kx_check_password(const char *user, const char *password)
{
    char h[160];
    int r = shadow_hash(user, h, sizeof h);
    if (r < 0) return -1;
    if (r == 0) return 0;
    if (h[0] == 0) return 1;                  /* no password set */
    if (strncmp(h, "$5k$", 4)) return 0;      /* locked ("!", "*") */
    char *salt = h + 4;
    char *dollar = strchr(salt, '$');
    if (!dollar) return 0;
    *dollar = 0;
    char *calc = kx_crypt(password, salt);
    *dollar = '$';
    return strcmp(calc, h) == 0;
}

int kx_filter_lines(const char *path, const char *name)
{
    int len;
    char *buf = slurp(path, &len);
    if (!buf) return -1;
    char *out = malloc(len + 1);
    int o = 0, removed = 0;
    size_t nl_ = strlen(name);
    for (char *line = buf; *line; ) {
        char *nl = strchr(line, '\n');
        size_t ll = nl ? (size_t)(nl - line) + 1 : strlen(line);
        if (!strncmp(line, name, nl_) && line[nl_] == ':') removed++;
        else { memcpy(out + o, line, ll); o += ll; }
        line += ll;
    }
    int fd = open(path, O_WRONLY | O_TRUNC);
    int ok = fd >= 0 && write(fd, out, o) == o;
    if (fd >= 0) close(fd);
    free(buf);
    free(out);
    return ok ? removed : -1;
}

int kx_append_line(const char *path, const char *line)
{
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT);
    if (fd < 0) return -1;
    int n = strlen(line);
    int ok = write(fd, line, n) == n && write(fd, "\n", 1) == 1;
    close(fd);
    return ok ? 0 : -1;
}

int kx_set_password(const char *user, const char *password)
{
    char line[256];
    if (password) snprintf(line, sizeof line, "%s:%s:", user, kx_crypt(password, kx_new_salt()));
    else snprintf(line, sizeof line, "%s:!:", user);
    if (kx_filter_lines("/etc/shadow", user) < 0) return -1;
    return kx_append_line("/etc/shadow", line);
}

int kx_read_password(const char *prompt, char *buf, int n)
{
    printf("%s", prompt);
    fflush(stdout);
    int old = kx_ttymode(TTY_NOECHO);
    int len = 0, r;
    char c;
    while (len < n - 1 && (r = read(0, &c, 1)) == 1 && c != '\n') buf[len++] = c;
    buf[len] = 0;
    kx_ttymode(old < 0 ? TTY_COOKED : old);
    printf("\n");
    return len;
}
