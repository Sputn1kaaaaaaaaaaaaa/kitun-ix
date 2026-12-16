/* Linker: ELF32 i386 relocatable objects and ar archives -> static executable.
 *
 * Layout matches libc/user.ld: .text at 0x40000000, then .rodata, then
 * .data on the next page, then .bss; `_end` marks the end of .bss.
 * Archives are searched at their position on the command line, repeatedly,
 * until no member resolves anything new.
 */
#include "cc.h"
#include <sys/stat.h>

enum { OUT_NONE, OUT_TEXT, OUT_RODATA, OUT_DATA, OUT_BSS };
enum { SHT_PROGBITS = 1, SHT_SYMTAB = 2, SHT_REL = 9, SHT_NOBITS = 8 };
enum { SHN_UNDEF = 0, SHN_ABS = 0xFFF1, SHN_COMMON = 0xFFF2 };

typedef struct {
    char *name;
    int type, flags, size, align, offset, link, info;
    int out;
    unsigned addr;
} ISec;

typedef struct {
    char *name;
    int bind, type, shndx;
    unsigned value, size;
} ISym;

typedef struct LObj LObj;
struct LObj {
    char *name;
    char *data;
    int len;
    int nsec;
    ISec *secs;
    int nsym;
    ISym *syms;
    int loaded;
    LObj *next;          /* loaded list */
    LObj *next_member;   /* archive member list */
};

typedef struct {
    char *name;
    LObj *obj;
    int shndx;
    unsigned value;
    int defined, weak, referenced;
    int common_size, common_align;
    unsigned addr;
} GSym;

static Map gsyms;
static LObj *loaded_head, *loaded_tail;
static int link_errors;

static void link_error(const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "ld: %s\n", msg);
    link_errors++;
}

static GSym *gsym(const char *name)
{
    GSym *g = map_get(&gsyms, name);
    if (g) return g;
    g = xcalloc(sizeof(GSym));
    g->name = xstrdup(name);
    map_put(&gsyms, g->name, g);
    return g;
}

/* ---------------- reading objects ---------------- */

static LObj *parse_object(char *name, char *data, int len)
{
    if (len < 52 || memcmp(data, "\x7f" "ELF", 4) || data[4] != 1 || data[5] != 1) {
        link_error("%s: not an ELF32 little-endian file", name);
        return NULL;
    }
    if (get_u16(data + 16) != 1 || get_u16(data + 18) != 3) {
        link_error("%s: not an i386 relocatable object", name);
        return NULL;
    }
    unsigned shoff = get_u32(data + 32);
    int shentsize = get_u16(data + 46);
    int shnum = get_u16(data + 48);
    int shstrndx = get_u16(data + 50);
    if (shoff + (unsigned)shnum * (unsigned)shentsize > (unsigned)len || shentsize < 40) {
        link_error("%s: bad section header table", name);
        return NULL;
    }
    LObj *o = xcalloc(sizeof(LObj));
    o->name = name;
    o->data = data;
    o->len = len;
    o->nsec = shnum;
    o->secs = xcalloc(sizeof(ISec) * (shnum ? shnum : 1));
    for (int i = 0; i < shnum; i++) {
        char *h = data + shoff + i * shentsize;
        ISec *s = &o->secs[i];
        s->type = get_u32(h + 4);
        s->flags = get_u32(h + 8);
        s->offset = get_u32(h + 16);
        s->size = get_u32(h + 20);
        s->link = get_u32(h + 24);
        s->info = get_u32(h + 28);
        s->align = get_u32(h + 32);
        if (s->align < 1) s->align = 1;
        s->name = (char *)(long)get_u32(h);   /* resolved below */
        if (s->type != SHT_NOBITS && (unsigned)s->offset + (unsigned)s->size > (unsigned)len) {
            link_error("%s: section out of bounds", name);
            return NULL;
        }
    }
    char *shstr = shstrndx < shnum ? data + o->secs[shstrndx].offset : NULL;
    for (int i = 0; i < shnum; i++) {
        unsigned off = (unsigned)(long)o->secs[i].name;
        o->secs[i].name = shstr ? shstr + off : "";
    }

    for (int i = 0; i < shnum; i++) {
        ISec *s = &o->secs[i];
        if (!(s->flags & 2)) continue;   /* SHF_ALLOC */
        if (!strncmp(s->name, ".note", 5) || !strncmp(s->name, ".eh_frame", 9) || !strcmp(s->name, ".comment"))
            continue;
        if (s->type == SHT_NOBITS) s->out = OUT_BSS;
        else if (s->flags & 4) s->out = OUT_TEXT;
        else if (s->flags & 1) s->out = OUT_DATA;
        else s->out = OUT_RODATA;
    }

    for (int i = 0; i < shnum; i++) {
        ISec *s = &o->secs[i];
        if (s->type != SHT_SYMTAB) continue;
        char *strtab = data + o->secs[s->link].offset;
        o->nsym = s->size / 16;
        o->syms = xcalloc(sizeof(ISym) * (o->nsym ? o->nsym : 1));
        for (int j = 0; j < o->nsym; j++) {
            char *e = data + s->offset + j * 16;
            ISym *y = &o->syms[j];
            y->name = strtab + get_u32(e);
            y->value = get_u32(e + 4);
            y->size = get_u32(e + 8);
            y->bind = (unsigned char)e[12] >> 4;
            y->type = e[12] & 15;
            y->shndx = get_u16(e + 14);
        }
        break;
    }
    return o;
}

static int defines_needed(LObj *o)
{
    for (int i = 1; i < o->nsym; i++) {
        ISym *y = &o->syms[i];
        if (y->bind == 0 || y->shndx == SHN_UNDEF || y->shndx == SHN_COMMON) continue;
        GSym *g = map_get(&gsyms, y->name);
        if (g && !g->defined && g->referenced) return 1;
    }
    return 0;
}

static void load_object(LObj *o)
{
    o->loaded = 1;
    o->next = NULL;
    if (loaded_tail) loaded_tail->next = o;
    else loaded_head = o;
    loaded_tail = o;
    for (int i = 1; i < o->nsym; i++) {
        ISym *y = &o->syms[i];
        if (y->bind == 0 || !y->name[0]) continue;
        GSym *g = gsym(y->name);
        if (y->shndx == SHN_UNDEF) {
            g->referenced = 1;
            continue;
        }
        if (y->shndx == SHN_COMMON) {
            g->referenced = 1;
            if (!g->defined) {
                if ((int)y->size > g->common_size) g->common_size = y->size;
                if ((int)y->value > g->common_align) g->common_align = y->value;
            }
            continue;
        }
        int weak = y->bind == 2;
        if (g->defined && !g->weak && !weak) {
            link_error("multiple definition of '%s' (%s and %s)", y->name, g->obj ? g->obj->name : "?", o->name);
            continue;
        }
        if (g->defined && weak) continue;
        g->defined = 1;
        g->weak = weak;
        g->obj = o;
        g->shndx = y->shndx;
        g->value = y->value;
        g->common_size = 0;
    }
}

/* ---------------- archives ---------------- */

static int ar_size(const char *p)
{
    int v = 0;
    for (int i = 0; i < 10 && p[i] >= '0' && p[i] <= '9'; i++) v = v * 10 + (p[i] - '0');
    return v;
}

static void load_archive(char *name, char *data, int len)
{
    LObj *members = NULL, **tail = &members;
    char *longnames = NULL;
    int pos = 8;
    while (pos + 60 <= len) {
        char *h = data + pos;
        int size = ar_size(h + 48);
        char *body = h + 60;
        if (pos + 60 + size > len) { link_error("%s: truncated archive", name); return; }
        char mname[256];
        int n = 0;
        if (h[0] == '/' && h[1] == '/' ) {
            longnames = body;
        } else if (h[0] == '/' && (h[1] == ' ' || !memcmp(h, "/SYM64/", 7))) {
            /* symbol index: not needed */
        } else {
            if (h[0] == '/' && longnames) {
                int off = 0;
                for (int i = 1; i < 16 && h[i] >= '0' && h[i] <= '9'; i++) off = off * 10 + (h[i] - '0');
                char *s = longnames + off;
                while (n < 255 && s[n] && s[n] != '/' && s[n] != '\n') { mname[n] = s[n]; n++; }
            } else {
                while (n < 16 && h[n] != '/' && h[n] != ' ') { mname[n] = h[n]; n++; }
            }
            mname[n] = 0;
            {
                LObj *o = parse_object(format("%s(%s)", name, mname), body, size);
                if (o) {
                    *tail = o;
                    tail = &o->next_member;
                }
            }
        }
        pos += 60 + size + (size & 1);
    }
    /* pull in members until nothing changes */
    int changed = 1;
    while (changed) {
        changed = 0;
        for (LObj *o = members; o; o = o->next_member) {
            if (o->loaded || !defines_needed(o)) continue;
            load_object(o);
            changed = 1;
        }
    }
}

/* ---------------- linking ---------------- */

void link_add(LinkJob *job, char *name, char *data, int len)
{
    if (job->nfiles == job->cap) {
        job->cap = job->cap ? job->cap * 2 : 16;
        job->files = xrealloc(job->files, sizeof(InputFile) * job->cap);
    }
    job->files[job->nfiles].name = name;
    job->files[job->nfiles].data = data;
    job->files[job->nfiles].len = len;
    job->nfiles++;
}

char *find_library(StrList *dirs, const char *name)
{
    for (int i = 0; i < dirs->len; i++) {
        char *p = format("%s/lib%s.a", dirs->items[i], name);
        if (file_exists(p)) return p;
        free(p);
    }
    return NULL;
}

static unsigned align_up(unsigned v, unsigned a)
{
    return (v + a - 1) & ~(a - 1);
}

static unsigned sym_addr(LObj *o, ISym *y, int *ok)
{
    *ok = 1;
    if (y->bind == 0 || y->type == 3) {
        if (y->shndx == SHN_ABS) return y->value;
        if (y->shndx == SHN_UNDEF || y->shndx >= o->nsec) { *ok = 0; return 0; }
        ISec *s = &o->secs[y->shndx];
        if (!s->out) { *ok = 0; return 0; }
        return s->addr + y->value;
    }
    GSym *g = map_get(&gsyms, y->name);
    if (!g) { *ok = 0; return 0; }
    if (g->defined || g->common_size) return g->addr;
    if (y->bind == 2) return 0;   /* undefined weak */
    *ok = 0;
    return 0;
}

int link_run(LinkJob *job)
{
    memset(&gsyms, 0, sizeof gsyms);
    loaded_head = loaded_tail = NULL;
    link_errors = 0;
    unsigned base = job->base ? job->base : 0x40000000u;
    char *entry = job->entry ? job->entry : "_start";
    gsym(entry)->referenced = 1;

    for (int i = 0; i < job->nfiles; i++) {
        InputFile *f = &job->files[i];
        if (f->len >= 8 && !memcmp(f->data, "!<arch>\n", 8)) {
            load_archive(f->name, f->data, f->len);
        } else {
            LObj *o = parse_object(f->name, f->data, f->len);
            if (o) load_object(o);
        }
    }
    if (link_errors) return 1;

    /* layout */
    unsigned addr = base;
    unsigned seg_end[5];
    unsigned seg_start[5];
    for (int kind = OUT_TEXT; kind <= OUT_BSS; kind++) {
        if (kind == OUT_RODATA) addr = align_up(addr, 16);
        if (kind == OUT_DATA) addr = align_up(addr, 4096);
        if (kind == OUT_BSS) addr = align_up(addr, 16);
        seg_start[kind] = addr;
        for (LObj *o = loaded_head; o; o = o->next) {
            for (int i = 0; i < o->nsec; i++) {
                ISec *s = &o->secs[i];
                if (s->out != kind) continue;
                addr = align_up(addr, s->align);
                s->addr = addr;
                addr += s->size;
            }
        }
        if (kind == OUT_BSS) {
            for (int i = 0; i < gsyms.cap; i++) {
                char *k = gsyms.keys[i];
                if (!k || k == (char *)-1) continue;
                GSym *g = gsyms.vals[i];
                if (g->defined || !g->common_size) continue;
                addr = align_up(addr, g->common_align > 0 ? g->common_align : 4);
                g->addr = addr;
                addr += g->common_size;
            }
        }
        seg_end[kind] = addr;
    }
    unsigned end = seg_end[OUT_BSS];

    /* symbol addresses */
    for (int i = 0; i < gsyms.cap; i++) {
        char *k = gsyms.keys[i];
        if (!k || k == (char *)-1) continue;
        GSym *g = gsyms.vals[i];
        if (!g->defined) continue;
        if (g->shndx == SHN_ABS) g->addr = g->value;
        else g->addr = g->obj->secs[g->shndx].addr + g->value;
    }
    struct { const char *name; unsigned value; } linker_syms[] = {
        { "_end", end }, { "end", end }, { "_edata", seg_end[OUT_DATA] }, { "edata", seg_end[OUT_DATA] },
        { "_etext", seg_end[OUT_TEXT] }, { "etext", seg_end[OUT_TEXT] }, { "__bss_start", seg_start[OUT_BSS] },
        { NULL, 0 }
    };
    for (int i = 0; linker_syms[i].name; i++) {
        GSym *g = map_get(&gsyms, linker_syms[i].name);
        if (g && !g->defined) {
            g->defined = 1;
            g->shndx = SHN_ABS;
            g->addr = linker_syms[i].value;
        }
    }

    /* image of everything up to the end of .data */
    unsigned image_size = seg_end[OUT_DATA] - base;
    char *image = xcalloc(image_size ? image_size : 1);
    for (LObj *o = loaded_head; o; o = o->next) {
        for (int i = 0; i < o->nsec; i++) {
            ISec *s = &o->secs[i];
            if (!s->out || s->out == OUT_BSS) continue;
            memcpy(image + (s->addr - base), o->data + s->offset, s->size);
        }
    }

    /* relocations */
    for (LObj *o = loaded_head; o; o = o->next) {
        for (int i = 0; i < o->nsec; i++) {
            ISec *r = &o->secs[i];
            if (r->type != SHT_REL) continue;
            if (r->info <= 0 || r->info >= o->nsec) continue;
            ISec *t = &o->secs[r->info];
            if (!t->out) continue;
            if (t->out == OUT_BSS) { link_error("%s: relocation in .bss", o->name); continue; }
            int n = r->size / 8;
            for (int j = 0; j < n; j++) {
                char *e = o->data + r->offset + j * 8;
                unsigned off = get_u32(e);
                unsigned info = get_u32(e + 4);
                int symi = info >> 8, type = info & 255;
                if (type == 0) continue;
                if (symi >= o->nsym) { link_error("%s: bad symbol index", o->name); continue; }
                if (off + 4 > (unsigned)t->size) { link_error("%s: relocation out of range", o->name); continue; }
                ISym *y = &o->syms[symi];
                int ok;
                unsigned S = sym_addr(o, y, &ok);
                if (!ok) {
                    if (y->bind != 0) {
                        GSym *g = map_get(&gsyms, y->name);
                        if (g) g->referenced = 2;
                        link_error("%s: undefined reference to '%s'", o->name, y->name);
                    } else {
                        link_error("%s: reference to a discarded section", o->name);
                    }
                    continue;
                }
                unsigned P = t->addr + off;
                char *field = image + (P - base);
                unsigned A = get_u32(field);
                if (type == 1) put_u32(field, S + A);
                else if (type == 2 || type == 4) put_u32(field, S + A - P);
                else link_error("%s: unsupported relocation type %d", o->name, type);
            }
        }
    }

    GSym *ge = map_get(&gsyms, entry);
    if (!ge || !ge->defined) link_error("undefined entry symbol '%s'", entry);
    if (link_errors) return 1;

    /* ELF executable: header + 2 program headers, contents at 0x1000 */
    Buf o = {0};
    buf_zero(&o, 52 + 2 * 32);
    char *h = o.data;
    memcpy(h, "\x7f" "ELF", 4);
    h[4] = 1;
    h[5] = 1;
    h[6] = 1;
    put_u16(h + 16, 2);          /* ET_EXEC */
    put_u16(h + 18, 3);          /* EM_386 */
    put_u32(h + 20, 1);
    put_u32(h + 24, ge->addr);   /* entry */
    put_u32(h + 28, 52);         /* phoff */
    put_u16(h + 40, 52);
    put_u16(h + 42, 32);
    put_u16(h + 44, 2);
    char *ph = h + 52;
    unsigned text_size = seg_end[OUT_RODATA] - base;
    put_u32(ph + 0, 1);                       /* PT_LOAD */
    put_u32(ph + 4, 0x1000);
    put_u32(ph + 8, base);
    put_u32(ph + 12, base);
    put_u32(ph + 16, text_size);
    put_u32(ph + 20, text_size);
    put_u32(ph + 24, 5);                      /* R+X */
    put_u32(ph + 28, 0x1000);
    ph += 32;
    unsigned dstart = seg_start[OUT_DATA];
    put_u32(ph + 0, 1);
    put_u32(ph + 4, 0x1000 + (dstart - base));
    put_u32(ph + 8, dstart);
    put_u32(ph + 12, dstart);
    put_u32(ph + 16, seg_end[OUT_DATA] - dstart);
    put_u32(ph + 20, end - dstart);
    put_u32(ph + 24, 6);                      /* R+W */
    put_u32(ph + 28, 0x1000);
    buf_zero(&o, 0x1000 - o.len);
    buf_write(&o, image, image_size);

    if (write_file(job->output, o.data, o.len) < 0) fatal("%s: cannot write", job->output);
    chmod(job->output, 0755);
    return 0;
}

int ld_main(int argc, char **argv)
{
    progname = "ld";
    LinkJob job = {0};
    StrList dirs = {0};
    job.output = "a.out";
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc) { job.output = argv[++i]; continue; }
        if (!strcmp(a, "-e") && i + 1 < argc) { job.entry = argv[++i]; continue; }
        if (!strcmp(a, "-m") && i + 1 < argc) { i++; continue; }
        if (!strcmp(a, "-T") && i + 1 < argc) { i++; continue; }   /* layout is built in */
        if (!strncmp(a, "-L", 2)) { strlist_push(&dirs, a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : "")); continue; }
        if (!strncmp(a, "-l", 2)) {
            char *name = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : "");
            char *p = find_library(&dirs, name);
            if (!p) fatal("cannot find -l%s", name);
            char *d;
            int len;
            if (read_file(p, &d, &len) < 0) fatal("%s: cannot open", p);
            link_add(&job, p, d, len);
            continue;
        }
        if (!strcmp(a, "-s") || !strcmp(a, "-static") || !strcmp(a, "-nostdlib") || !strncmp(a, "--", 2) ||
            !strncmp(a, "-T", 2) || !strncmp(a, "-z", 2))
            continue;
        if (a[0] == '-') fatal("unknown option: %s", a);
        char *d;
        int len;
        if (read_file(a, &d, &len) < 0) fatal("%s: cannot open", a);
        link_add(&job, a, d, len);
    }
    if (!job.nfiles) {
        fprintf(stderr, "usage: ld [-o out] [-e entry] [-L dir] [-l name] files...\n");
        return 1;
    }
    return link_run(&job);
}
