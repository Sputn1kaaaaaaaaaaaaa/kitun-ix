/* ar: create, list, extract and delete members of System V / GNU archives.
 *   ar rcs lib.a a.o b.o   add or replace members (c and s are accepted)
 *   ar t lib.a             list members
 *   ar x lib.a [names]     extract members
 *   ar d lib.a names       delete members
 * No symbol index is written: kcc's ld scans the members directly.
 */
#include "cc.h"

typedef struct {
    char *name;
    char *data;
    int len;
} ArMember;

static ArMember *mems;
static int nmems, capmems;

static void add_member(char *name, char *data, int len)
{
    if (nmems == capmems) {
        capmems = capmems ? capmems * 2 : 16;
        mems = xrealloc(mems, sizeof(ArMember) * capmems);
    }
    mems[nmems].name = name;
    mems[nmems].data = data;
    mems[nmems].len = len;
    nmems++;
}

static int read_archive(const char *path)
{
    char *data;
    int len;
    if (read_file(path, &data, &len) < 0) return 0;
    if (len < 8 || memcmp(data, "!<arch>\n", 8)) fatal("%s: not an archive", path);
    char *longnames = NULL;
    int pos = 8;
    while (pos + 60 <= len) {
        char *h = data + pos;
        int size = 0;
        for (int i = 48; i < 58 && h[i] >= '0' && h[i] <= '9'; i++) size = size * 10 + (h[i] - '0');
        char *body = h + 60;
        if (pos + 60 + size > len) fatal("%s: truncated archive", path);
        if (h[0] == '/' && h[1] == '/') {
            longnames = body;
        } else if (h[0] == '/' && (h[1] == ' ' || !memcmp(h, "/SYM64/", 7))) {
            /* symbol index: dropped */
        } else {
            char name[256];
            int n = 0;
            if (h[0] == '/' && longnames) {
                int off = 0;
                for (int i = 1; i < 16 && h[i] >= '0' && h[i] <= '9'; i++) off = off * 10 + (h[i] - '0');
                char *s = longnames + off;
                while (n < 255 && s[n] && s[n] != '/' && s[n] != '\n') { name[n] = s[n]; n++; }
            } else {
                while (n < 16 && h[n] != '/' && h[n] != ' ') { name[n] = h[n]; n++; }
            }
            name[n] = 0;
            add_member(xstrdup(name), body, size);
        }
        pos += 60 + size + (size & 1);
    }
    return 1;
}

static void header_field(Buf *b, const char *s, int width)
{
    int n = strlen(s);
    if (n > width) n = width;
    buf_write(b, s, n);
    for (int i = n; i < width; i++) buf_putc(b, ' ');
}

static void write_header(Buf *b, const char *name, int size)
{
    header_field(b, name, 16);
    header_field(b, "0", 12);
    header_field(b, "0", 6);
    header_field(b, "0", 6);
    header_field(b, "644", 8);
    char sz[16];
    snprintf(sz, sizeof sz, "%d", size);
    header_field(b, sz, 10);
    buf_puts(b, "`\n");
}

static void write_archive(const char *path)
{
    Buf b = {0};
    buf_puts(&b, "!<arch>\n");
    Buf longnames = {0};
    int *longoff = xcalloc(sizeof(int) * (nmems ? nmems : 1));
    for (int i = 0; i < nmems; i++) {
        if ((int)strlen(mems[i].name) > 15) {
            longoff[i] = longnames.len;
            buf_puts(&longnames, mems[i].name);
            buf_puts(&longnames, "/\n");
        } else {
            longoff[i] = -1;
        }
    }
    if (longnames.len) {
        write_header(&b, "//", longnames.len);
        buf_write(&b, longnames.data, longnames.len);
        if (longnames.len & 1) buf_putc(&b, '\n');
    }
    for (int i = 0; i < nmems; i++) {
        char name[32];
        if (longoff[i] >= 0) snprintf(name, sizeof name, "/%d", longoff[i]);
        else snprintf(name, sizeof name, "%s/", mems[i].name);
        write_header(&b, name, mems[i].len);
        buf_write(&b, mems[i].data, mems[i].len);
        if (mems[i].len & 1) buf_putc(&b, '\n');
    }
    if (write_file(path, b.data, b.len) < 0) fatal("%s: cannot write", path);
}

static int find_member(const char *name)
{
    for (int i = 0; i < nmems; i++)
        if (!strcmp(mems[i].name, name)) return i;
    return -1;
}

static int wanted(int argc, char **argv, int first, const char *name)
{
    if (first >= argc) return 1;
    for (int i = first; i < argc; i++)
        if (!strcmp(path_base(argv[i]), name)) return 1;
    return 0;
}

int ar_main(int argc, char **argv)
{
    progname = "ar";
    if (argc < 3) {
        fprintf(stderr, "usage: ar {r|t|x|d}[cvs] archive [files...]\n");
        return 1;
    }
    char *ops = argv[1];
    if (*ops == '-') ops++;
    char op = 0;
    int verbose = 0, create = 0;
    for (char *p = ops; *p; p++) {
        if (strchr("rtxdq", *p)) {
            if (op) fatal("only one operation may be given");
            op = *p == 'q' ? 'r' : *p;
        } else if (*p == 'v') verbose = 1;
        else if (*p == 'c') create = 1;
        else if (*p == 's' || *p == 'u' || *p == 'D' || *p == 'U') continue;
        else fatal("unknown modifier '%c'", *p);
    }
    if (!op) fatal("no operation given (r, t, x or d)");
    char *archive = argv[2];
    int exists = read_archive(archive);

    if (op == 'r') {
        if (!exists && !create) fprintf(stderr, "ar: creating %s\n", archive);
        for (int i = 3; i < argc; i++) {
            char *data;
            int len;
            if (read_file(argv[i], &data, &len) < 0) fatal("%s: cannot open", argv[i]);
            char *name = path_base(argv[i]);
            int k = find_member(name);
            if (k >= 0) {
                mems[k].data = data;
                mems[k].len = len;
                if (verbose) printf("r - %s\n", name);
            } else {
                add_member(name, data, len);
                if (verbose) printf("a - %s\n", name);
            }
        }
        write_archive(archive);
        return 0;
    }
    if (!exists) fatal("%s: cannot open", archive);
    if (op == 't') {
        for (int i = 0; i < nmems; i++)
            if (wanted(argc, argv, 3, mems[i].name)) printf("%s\n", mems[i].name);
        return 0;
    }
    if (op == 'x') {
        for (int i = 0; i < nmems; i++) {
            if (!wanted(argc, argv, 3, mems[i].name)) continue;
            if (verbose) printf("x - %s\n", mems[i].name);
            if (write_file(mems[i].name, mems[i].data, mems[i].len) < 0) fatal("%s: cannot write", mems[i].name);
        }
        return 0;
    }
    /* d */
    int j = 0;
    for (int i = 0; i < nmems; i++) {
        if (argc > 3 && wanted(argc, argv, 3, mems[i].name)) {
            if (verbose) printf("d - %s\n", mems[i].name);
            continue;
        }
        mems[j++] = mems[i];
    }
    nmems = j;
    write_archive(archive);
    return 0;
}
