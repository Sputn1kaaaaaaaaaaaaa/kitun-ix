/* Assembler: AT&T-syntax i386 assembly -> ELF32 relocatable object.
 *
 * Single pass. Every branch to a label uses the 32-bit relative form, so an
 * instruction's size never depends on a label's value; references are
 * recorded as fixups and resolved (or turned into relocations) at the end.
 */
#include "cc.h"

enum { R_386_32 = 1, R_386_PC32 = 2 };
enum { SHF_WRITE = 1, SHF_ALLOC = 2, SHF_EXECINSTR = 4 };

typedef struct Section Section;
typedef struct Sym Sym;

typedef struct {
    int offset;
    Sym *sym;          /* NULL: relative to section `sec` */
    Section *sec;
    int type;
} ARel;

struct Section {
    char *name;
    int is_bss;
    int flags;
    Buf data;
    int bss_size;
    int align;
    ARel *rels;
    int nrels, relcap;
    int index;
    int sym_index;
    Section *next;
};

struct Sym {
    char *name;
    Section *sec;
    int value;
    int defined;
    int global;
    int weak;
    int is_equ;
    int common_size, common_align;
    int index;
    int referenced;
    Sym *next;
};

typedef struct {
    Sym *sym;
    int val;
} Expr;

typedef struct Fixup Fixup;
struct Fixup {
    Fixup *next;
    Section *sec;
    int offset;
    Sym *sym;
    int val;
    int pcrel;
    int line;
};

enum { OP_REG, OP_IMM, OP_MEM };

typedef struct {
    int kind;
    int reg, size;     /* OP_REG */
    Expr e;            /* OP_IMM value / OP_MEM displacement */
    int base, index, scale;
    int indirect;      /* leading '*' */
} Operand;

static const char *as_file;
static int as_line;
static int as_errors;
static Section *sections, *sections_tail;
static Section *cur;
static Map symtab;
static Sym *sym_list, *sym_tail;
static Fixup *fixups;
static int numlabel_count[10];

static void as_error(const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s:%d: error: %s\n", as_file, as_line, msg);
    as_errors++;
}

/* ---------------- sections and symbols ---------------- */

static Section *get_section(const char *name)
{
    for (Section *s = sections; s; s = s->next)
        if (!strcmp(s->name, name)) return s;
    Section *s = xcalloc(sizeof(Section));
    s->name = xstrdup(name);
    s->align = 1;
    if (!strncmp(name, ".text", 5)) s->flags = SHF_ALLOC | SHF_EXECINSTR;
    else if (!strncmp(name, ".data", 5)) s->flags = SHF_ALLOC | SHF_WRITE;
    else if (!strncmp(name, ".bss", 4)) { s->flags = SHF_ALLOC | SHF_WRITE; s->is_bss = 1; }
    else if (!strncmp(name, ".rodata", 7)) s->flags = SHF_ALLOC;
    else s->flags = 0;
    if (sections_tail) sections_tail->next = s;
    else sections = s;
    sections_tail = s;
    return s;
}

static Sym *get_sym(const char *name)
{
    Sym *s = map_get(&symtab, name);
    if (s) return s;
    s = xcalloc(sizeof(Sym));
    s->name = xstrdup(name);
    map_put(&symtab, s->name, s);
    if (sym_tail) sym_tail->next = s;
    else sym_list = s;
    sym_tail = s;
    return s;
}

static int cur_offset(void)
{
    return cur->is_bss ? cur->bss_size : cur->data.len;
}

static void define_label(const char *name)
{
    Sym *s = get_sym(name);
    if (s->defined) {
        as_error("symbol '%s' is already defined", name);
        return;
    }
    s->defined = 1;
    s->sec = cur;
    s->value = cur_offset();
}

static int is_local_name(const char *name)
{
    return name[0] == '.' && name[1] == 'L';
}

/* ---------------- emitting ---------------- */

static void emit8(int v)
{
    if (cur->is_bss) {
        if (v & 0xff) as_error("non-zero data in a bss section");
        cur->bss_size++;
        return;
    }
    buf_u8(&cur->data, v);
}

static void emit16(int v) { emit8(v); emit8(v >> 8); }
static void emit32(int v) { emit8(v); emit8(v >> 8); emit8(v >> 16); emit8(v >> 24); }

static void add_fixup(Expr *e, int pcrel)
{
    Fixup *f = xcalloc(sizeof(Fixup));
    f->sec = cur;
    f->offset = cur_offset();
    f->sym = e->sym;
    f->val = e->val;
    f->pcrel = pcrel;
    f->line = as_line;
    f->next = fixups;
    fixups = f;
    e->sym->referenced = 1;
}

static void emit_expr32(Expr *e)
{
    if (e->sym) {
        if (cur->is_bss) { as_error("relocation in a bss section"); return; }
        add_fixup(e, 0);
        emit32(0);
    } else {
        emit32(e->val);
    }
}

static void emit_rel32(Expr *e)
{
    if (!e->sym) {
        as_error("branch target must be a label");
        emit32(0);
        return;
    }
    add_fixup(e, 1);
    emit32(0);
}

/* ---------------- lexing helpers ---------------- */

static char *skip_ws(char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static int is_sym_start(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.';
}

static int is_sym_char(int c)
{
    return is_sym_start(c) || (c >= '0' && c <= '9') || c == '$';
}

static int is_digit_c(int c) { return c >= '0' && c <= '9'; }

static char *read_symbol(char **pp)
{
    char *p = *pp, *start = p;
    while (is_sym_char(*p)) p++;
    *pp = p;
    return xstrndup(start, (int)(p - start));
}

static int parse_number(char **pp, int *out)
{
    char *p = *pp;
    unsigned v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!(is_digit_c(*p) || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F'))) return 0;
        for (;;) {
            int c = *p, d;
            if (is_digit_c(c)) d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            v = v * 16 + (unsigned)d;
            p++;
        }
    } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B') && (p[2] == '0' || p[2] == '1')) {
        p += 2;
        while (*p == '0' || *p == '1') v = v * 2 + (unsigned)(*p++ - '0');
    } else if (p[0] == '0' && is_digit_c(p[1])) {
        while (*p >= '0' && *p <= '7') v = v * 8 + (unsigned)(*p++ - '0');
    } else if (is_digit_c(*p)) {
        while (is_digit_c(*p)) v = v * 10 + (unsigned)(*p++ - '0');
    } else {
        return 0;
    }
    *out = (int)v;
    *pp = p;
    return 1;
}

static char *numlabel_name(int n, int k)
{
    return format(".L.num.%d.%d", n, k);
}

/* term := [-~+] (number | 'c | symbol | Nb | Nf) */
static int parse_term(char **pp, Expr *e)
{
    char *p = skip_ws(*pp);
    e->sym = NULL;
    e->val = 0;
    if (*p == '-' || *p == '~' || *p == '+') {
        char op = *p;
        Expr sub;
        p++;
        if (!parse_term(&p, &sub)) return 0;
        if (sub.sym && op != '+') { as_error("cannot negate a symbol"); return 0; }
        e->sym = sub.sym;
        e->val = op == '-' ? (int)(0u - (unsigned)sub.val) : op == '~' ? ~sub.val : sub.val;
        *pp = p;
        return 1;
    }
    if (*p == '\'') {
        p++;
        int c = (unsigned char)*p++;
        if (c == '\\') {
            int d = *p++;
            c = d == 'n' ? 10 : d == 't' ? 9 : d == '0' ? 0 : d == 'r' ? 13 : d;
        }
        if (*p == '\'') p++;
        e->val = c;
        *pp = p;
        return 1;
    }
    if (is_digit_c(*p)) {
        /* numeric local label reference: 1b / 1f */
        if (p[1] == 'b' || p[1] == 'f') {
            if (!is_sym_char(p[2])) {
                int n = *p - '0';
                int k = p[1] == 'b' ? numlabel_count[n] : numlabel_count[n] + 1;
                if (k == 0) { as_error("undefined local label %cb", *p); return 0; }
                e->sym = get_sym(numlabel_name(n, k));
                *pp = p + 2;
                return 1;
            }
        }
        if (!parse_number(&p, &e->val)) return 0;
        *pp = p;
        return 1;
    }
    if (is_sym_start(*p)) {
        char *name = read_symbol(&p);
        if (!strcmp(name, ".")) {
            char *tmp = format(".L.dot.%d.%d", as_line, cur_offset());
            Sym *s = get_sym(tmp);
            if (!s->defined) define_label(tmp);
            e->sym = s;
        } else {
            Sym *s = get_sym(name);
            if (s->is_equ) e->val = s->value;
            else e->sym = s;
        }
        *pp = p;
        return 1;
    }
    return 0;
}

static int parse_expr(char **pp, Expr *e)
{
    if (!parse_term(pp, e)) return 0;
    for (;;) {
        char *p = skip_ws(*pp);
        if (*p != '+' && *p != '-') return 1;
        char op = *p++;
        Expr t;
        if (!parse_term(&p, &t)) return 0;
        if (t.sym) {
            if (op == '+' && !e->sym) {
                e->sym = t.sym;
            } else if (op == '-' && e->sym && e->sym->defined && t.sym->defined && e->sym->sec == t.sym->sec) {
                e->val += e->sym->value - t.sym->value;
                e->sym = NULL;
            } else {
                as_error("unsupported symbol arithmetic");
                return 0;
            }
            e->val = op == '+' ? (int)((unsigned)e->val + (unsigned)t.val) : (int)((unsigned)e->val - (unsigned)t.val);
        } else {
            e->val = op == '+' ? (int)((unsigned)e->val + (unsigned)t.val) : (int)((unsigned)e->val - (unsigned)t.val);
        }
        *pp = p;
    }
}

/* ---------------- operands ---------------- */

static const char *reg_names[3][8] = {
    { "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh" },
    { "ax", "cx", "dx", "bx", "sp", "bp", "si", "di" },
    { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" },
};

static int parse_reg(char **pp, int *reg, int *size)
{
    char *p = *pp;
    if (*p != '%') return 0;
    p++;
    char name[8];
    int n = 0;
    while (((*p >= 'a' && *p <= 'z') || is_digit_c(*p)) && n < 7) name[n++] = *p++;
    name[n] = 0;
    for (int s = 0; s < 3; s++) {
        for (int r = 0; r < 8; r++) {
            if (!strcmp(name, reg_names[s][r])) {
                *reg = r;
                *size = s == 0 ? 1 : s == 1 ? 2 : 4;
                *pp = p;
                return 1;
            }
        }
    }
    as_error("unknown register %%%s", name);
    return 0;
}

static int parse_operand(char *p, Operand *op)
{
    memset(op, 0, sizeof *op);
    op->base = op->index = -1;
    op->scale = 1;
    p = skip_ws(p);
    if (*p == '*') {
        op->indirect = 1;
        p = skip_ws(p + 1);
    }
    if (*p == '%') {
        op->kind = OP_REG;
        if (!parse_reg(&p, &op->reg, &op->size)) return 0;
        return 1;
    }
    if (*p == '$') {
        op->kind = OP_IMM;
        p++;
        if (!parse_expr(&p, &op->e)) { as_error("bad immediate"); return 0; }
        return 1;
    }
    op->kind = OP_MEM;
    if (*p != '(') {
        if (!parse_expr(&p, &op->e)) { as_error("bad operand"); return 0; }
        p = skip_ws(p);
    }
    if (*p == '(') {
        p = skip_ws(p + 1);
        int sz;
        if (*p == '%') {
            if (!parse_reg(&p, &op->base, &sz)) return 0;
            if (sz != 4) { as_error("address registers must be 32-bit"); return 0; }
            p = skip_ws(p);
        }
        if (*p == ',') {
            p = skip_ws(p + 1);
            if (*p == '%') {
                if (!parse_reg(&p, &op->index, &sz)) return 0;
                if (sz != 4 || op->index == 4) { as_error("bad index register"); return 0; }
                p = skip_ws(p);
            }
            if (*p == ',') {
                p = skip_ws(p + 1);
                int sc = 0;
                if (!parse_number(&p, &sc) || (sc != 1 && sc != 2 && sc != 4 && sc != 8)) {
                    as_error("bad scale");
                    return 0;
                }
                op->scale = sc;
                p = skip_ws(p);
            }
        }
        if (*p != ')') { as_error("expected ')'"); return 0; }
        p++;
    }
    p = skip_ws(p);
    if (*p) { as_error("junk after operand: %s", p); return 0; }
    return 1;
}

/* Split "a, b, c" at top-level commas (not inside parentheses or quotes). */
static int split_operands(char *s, char **out, int max)
{
    int n = 0, depth = 0;
    s = skip_ws(s);
    if (!*s) return 0;
    out[n++] = s;
    for (char *p = s; *p; p++) {
        if (*p == '(') depth++;
        else if (*p == ')') depth--;
        else if (*p == '\'' && p[1]) p++;
        else if (*p == ',' && depth == 0) {
            *p = 0;
            if (n == max) { as_error("too many operands"); return -1; }
            out[n++] = skip_ws(p + 1);
        }
    }
    for (int i = 0; i < n; i++) {
        int len = strlen(out[i]);
        while (len > 0 && (out[i][len - 1] == ' ' || out[i][len - 1] == '\t')) out[i][--len] = 0;
    }
    return n;
}

/* ---------------- encoding ---------------- */

static int fits8(Expr *e)
{
    return !e->sym && e->val >= -128 && e->val <= 127;
}

static void emit_modrm_rm(int regfield, Operand *op)
{
    if (op->kind == OP_REG) {
        emit8(0xC0 | (regfield << 3) | op->reg);
        return;
    }
    Expr *d = &op->e;
    int base = op->base, index = op->index;
    int ss = op->scale == 1 ? 0 : op->scale == 2 ? 1 : op->scale == 4 ? 2 : 3;
    if (base < 0 && index < 0) {
        emit8((regfield << 3) | 5);
        emit_expr32(d);
        return;
    }
    if (base < 0) {
        emit8((regfield << 3) | 4);
        emit8((ss << 6) | (index << 3) | 5);
        emit_expr32(d);
        return;
    }
    int mod;
    if (!d->sym && d->val == 0 && base != 5) mod = 0;
    else if (fits8(d)) mod = 1;
    else mod = 2;
    if (index < 0 && base != 4) {
        emit8((mod << 6) | (regfield << 3) | base);
    } else {
        emit8((mod << 6) | (regfield << 3) | 4);
        emit8((ss << 6) | ((index < 0 ? 4 : index) << 3) | base);
    }
    if (mod == 1) emit8(d->val);
    else if (mod == 2) emit_expr32(d);
}

static void emit_imm(Expr *e, int size)
{
    if (size == 1) {
        if (e->sym) as_error("symbol in an 8-bit immediate");
        emit8(e->val);
    } else if (size == 2) {
        if (e->sym) as_error("symbol in a 16-bit immediate");
        emit16(e->val);
    } else {
        emit_expr32(e);
    }
}

static void size_prefix(int size)
{
    if (size == 2) emit8(0x66);
}

static const char *cc_names[] = {
    "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g",
};

static int parse_cc(const char *s)
{
    static const struct { const char *name; int cc; } alias[] = {
        { "c", 2 }, { "nae", 2 }, { "nb", 3 }, { "nc", 3 }, { "z", 4 }, { "nz", 5 }, { "na", 6 },
        { "nbe", 7 }, { "pe", 10 }, { "po", 11 }, { "nge", 12 }, { "nl", 13 }, { "ng", 14 }, { "nle", 15 },
        { NULL, 0 }
    };
    for (int i = 0; i < 16; i++)
        if (!strcmp(s, cc_names[i])) return i;
    for (int i = 0; alias[i].name; i++)
        if (!strcmp(s, alias[i].name)) return alias[i].cc;
    return -1;
}

static int operand_size(int suffix, Operand *ops, int n)
{
    if (suffix) return suffix;
    for (int i = n - 1; i >= 0; i--)
        if (ops[i].kind == OP_REG) return ops[i].size;
    return 0;
}

static const char *alu_names[] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp", NULL };
static const char *shift_names[] = { "rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar", NULL };
static const int shift_ext[] = { 0, 1, 2, 3, 4, 5, 4, 7 };
static const char *unary_names[] = { "not", "neg", "mul", "imul", "div", "idiv", NULL };
static const int unary_ext[] = { 2, 3, 4, 5, 6, 7 };

static int find_name(const char **names, const char *s)
{
    for (int i = 0; names[i]; i++)
        if (!strcmp(names[i], s)) return i;
    return -1;
}

static int need_size(int size, const char *mn)
{
    if (!size) {
        as_error("ambiguous operand size for '%s'", mn);
        return 0;
    }
    return 1;
}

/* Instructions with no operands (exact names). */
static int simple_insn(const char *mn)
{
    static const struct { const char *name; int b1, b2; } t[] = {
        { "ret", 0xC3, -1 }, { "retl", 0xC3, -1 }, { "leave", 0xC9, -1 }, { "leavel", 0xC9, -1 },
        { "nop", 0x90, -1 }, { "hlt", 0xF4, -1 }, { "cltd", 0x99, -1 }, { "cdq", 0x99, -1 },
        { "cwtl", 0x98, -1 }, { "cwde", 0x98, -1 }, { "int3", 0xCC, -1 }, { "cli", 0xFA, -1 },
        { "sti", 0xFB, -1 }, { "clc", 0xF8, -1 }, { "stc", 0xF9, -1 }, { "cld", 0xFC, -1 },
        { "std", 0xFD, -1 }, { "pushf", 0x9C, -1 }, { "pushfl", 0x9C, -1 }, { "popf", 0x9D, -1 },
        { "popfl", 0x9D, -1 }, { "pusha", 0x60, -1 }, { "pushal", 0x60, -1 }, { "popa", 0x61, -1 },
        { "popal", 0x61, -1 }, { "iret", 0xCF, -1 }, { "iretl", 0xCF, -1 },
        { "movsb", 0xA4, -1 }, { "movsw", 0x66, 0xA5 }, { "movsl", 0xA5, -1 },
        { "stosb", 0xAA, -1 }, { "stosw", 0x66, 0xAB }, { "stosl", 0xAB, -1 },
        { "lodsb", 0xAC, -1 }, { "lodsl", 0xAD, -1 }, { "cmpsb", 0xA6, -1 }, { "cmpsl", 0xA7, -1 },
        { "scasb", 0xAE, -1 }, { "scasl", 0xAF, -1 },
        { NULL, 0, 0 }
    };
    for (int i = 0; t[i].name; i++) {
        if (!strcmp(t[i].name, mn)) {
            emit8(t[i].b1);
            if (t[i].b2 >= 0) emit8(t[i].b2);
            return 1;
        }
    }
    return 0;
}

static void assemble_insn(char *mn, char *rest)
{
    char *opstr[4];
    Operand ops[4];
    int n = split_operands(rest, opstr, 4);
    if (n < 0) return;
    for (int i = 0; i < n; i++)
        if (!parse_operand(opstr[i], &ops[i])) return;

    if (n == 0 && simple_insn(mn)) return;

    /* control flow */
    if (!strcmp(mn, "jmp") || !strcmp(mn, "call") || !strcmp(mn, "calll") || !strcmp(mn, "jmpl")) {
        int is_call = mn[0] == 'c';
        if (n != 1) { as_error("%s needs one operand", mn); return; }
        if (ops[0].indirect || ops[0].kind == OP_REG) {
            emit8(0xFF);
            emit_modrm_rm(is_call ? 2 : 4, &ops[0]);
            return;
        }
        if (ops[0].kind != OP_MEM || ops[0].base >= 0 || ops[0].index >= 0) { as_error("bad branch target"); return; }
        emit8(is_call ? 0xE8 : 0xE9);
        emit_rel32(&ops[0].e);
        return;
    }
    if ((!strcmp(mn, "ret") || !strcmp(mn, "retl")) && n == 1 && ops[0].kind == OP_IMM) {
        emit8(0xC2);
        emit16(ops[0].e.val);
        return;
    }
    if (!strcmp(mn, "int") && n == 1 && ops[0].kind == OP_IMM) {
        emit8(0xCD);
        emit8(ops[0].e.val);
        return;
    }
    if (mn[0] == 'j' && parse_cc(mn + 1) >= 0) {
        if (n != 1 || ops[0].kind != OP_MEM) { as_error("bad conditional jump"); return; }
        emit8(0x0F);
        emit8(0x80 + parse_cc(mn + 1));
        emit_rel32(&ops[0].e);
        return;
    }
    if (!strncmp(mn, "set", 3) && parse_cc(mn + 3) >= 0) {
        if (n != 1 || (ops[0].kind == OP_REG && ops[0].size != 1)) { as_error("bad set%s operand", mn + 3); return; }
        emit8(0x0F);
        emit8(0x90 + parse_cc(mn + 3));
        emit_modrm_rm(0, &ops[0]);
        return;
    }

    /* movzx / movsx family (explicit names) */
    static const struct { const char *name; int op2, prefix, srcsize; } ext[] = {
        { "movzbl", 0xB6, 0, 1 }, { "movzwl", 0xB7, 0, 2 }, { "movsbl", 0xBE, 0, 1 },
        { "movswl", 0xBF, 0, 2 }, { "movzbw", 0xB6, 1, 1 }, { "movsbw", 0xBE, 1, 1 },
        { NULL, 0, 0, 0 }
    };
    for (int i = 0; ext[i].name; i++) {
        if (strcmp(mn, ext[i].name)) continue;
        if (n != 2 || ops[1].kind != OP_REG || ops[0].kind == OP_IMM ||
            (ops[0].kind == OP_REG && ops[0].size != ext[i].srcsize)) {
            as_error("bad operands for %s", mn);
            return;
        }
        if (ext[i].prefix) emit8(0x66);
        emit8(0x0F);
        emit8(ext[i].op2);
        emit_modrm_rm(ops[1].reg, &ops[0]);
        return;
    }

    /* split a size suffix off the mnemonic */
    char base[16];
    int suffix = 0;
    int len = strlen(mn);
    if (len >= (int)sizeof base) { as_error("unknown instruction '%s'", mn); return; }
    strcpy(base, mn);
    int known = find_name(alu_names, base) >= 0 || find_name(shift_names, base) >= 0 ||
                find_name(unary_names, base) >= 0 || !strcmp(base, "mov") || !strcmp(base, "test") ||
                !strcmp(base, "lea") || !strcmp(base, "push") || !strcmp(base, "pop") ||
                !strcmp(base, "inc") || !strcmp(base, "dec") || !strcmp(base, "xchg");
    if (!known && len > 1 && strchr("bwl", base[len - 1])) {
        suffix = base[len - 1] == 'b' ? 1 : base[len - 1] == 'w' ? 2 : 4;
        base[len - 1] = 0;
    }
    int size = operand_size(suffix, ops, n);

    int k;
    if ((k = find_name(alu_names, base)) >= 0) {
        if (n != 2) { as_error("%s needs two operands", base); return; }
        Operand *src = &ops[0], *dst = &ops[1];
        if (!need_size(size, mn)) return;
        if (dst->kind == OP_IMM) { as_error("immediate destination"); return; }
        if (src->kind == OP_IMM) {
            size_prefix(size);
            if (size == 1) {
                emit8(0x80);
                emit_modrm_rm(k, dst);
                emit_imm(&src->e, 1);
            } else if (fits8(&src->e)) {
                emit8(0x83);
                emit_modrm_rm(k, dst);
                emit8(src->e.val);
            } else {
                emit8(0x81);
                emit_modrm_rm(k, dst);
                emit_imm(&src->e, size);
            }
            return;
        }
        if (src->kind == OP_REG) {
            size_prefix(size);
            emit8(k * 8 + (size == 1 ? 0 : 1));
            emit_modrm_rm(src->reg, dst);
            return;
        }
        if (dst->kind != OP_REG) { as_error("too many memory operands"); return; }
        size_prefix(size);
        emit8(k * 8 + (size == 1 ? 2 : 3));
        emit_modrm_rm(dst->reg, src);
        return;
    }

    if (!strcmp(base, "mov")) {
        if (n != 2) { as_error("mov needs two operands"); return; }
        Operand *src = &ops[0], *dst = &ops[1];
        if (!need_size(size, mn)) return;
        if (src->kind == OP_IMM) {
            size_prefix(size);
            if (dst->kind == OP_REG) {
                emit8((size == 1 ? 0xB0 : 0xB8) + dst->reg);
                emit_imm(&src->e, size);
            } else {
                emit8(size == 1 ? 0xC6 : 0xC7);
                emit_modrm_rm(0, dst);
                emit_imm(&src->e, size);
            }
            return;
        }
        if (src->kind == OP_REG) {
            size_prefix(size);
            emit8(size == 1 ? 0x88 : 0x89);
            emit_modrm_rm(src->reg, dst);
            return;
        }
        if (dst->kind != OP_REG) { as_error("too many memory operands"); return; }
        size_prefix(size);
        emit8(size == 1 ? 0x8A : 0x8B);
        emit_modrm_rm(dst->reg, src);
        return;
    }

    if (!strcmp(base, "test") || !strcmp(base, "xchg")) {
        int is_test = base[0] == 't';
        if (n != 2 || !need_size(size, mn)) { if (n != 2) as_error("%s needs two operands", base); return; }
        Operand *a = &ops[0], *b = &ops[1];
        if (is_test && a->kind == OP_IMM) {
            size_prefix(size);
            emit8(size == 1 ? 0xF6 : 0xF7);
            emit_modrm_rm(0, b);
            emit_imm(&a->e, size);
            return;
        }
        Operand *r = a->kind == OP_REG ? a : b;
        Operand *m = a->kind == OP_REG ? b : a;
        if (r->kind != OP_REG) { as_error("bad operands for %s", base); return; }
        size_prefix(size);
        emit8(is_test ? (size == 1 ? 0x84 : 0x85) : (size == 1 ? 0x86 : 0x87));
        emit_modrm_rm(r->reg, m);
        return;
    }

    if (!strcmp(base, "lea")) {
        if (n != 2 || ops[0].kind != OP_MEM || ops[1].kind != OP_REG) { as_error("bad operands for lea"); return; }
        size_prefix(ops[1].size);
        emit8(0x8D);
        emit_modrm_rm(ops[1].reg, &ops[0]);
        return;
    }

    if (!strcmp(base, "push")) {
        if (n != 1) { as_error("push needs one operand"); return; }
        if (ops[0].kind == OP_REG) {
            size_prefix(ops[0].size);
            emit8(0x50 + ops[0].reg);
        } else if (ops[0].kind == OP_IMM) {
            if (fits8(&ops[0].e)) {
                emit8(0x6A);
                emit8(ops[0].e.val);
            } else {
                emit8(0x68);
                emit_imm(&ops[0].e, 4);
            }
        } else {
            emit8(0xFF);
            emit_modrm_rm(6, &ops[0]);
        }
        return;
    }

    if (!strcmp(base, "pop")) {
        if (n != 1 || ops[0].kind == OP_IMM) { as_error("bad operand for pop"); return; }
        if (ops[0].kind == OP_REG) {
            size_prefix(ops[0].size);
            emit8(0x58 + ops[0].reg);
        } else {
            emit8(0x8F);
            emit_modrm_rm(0, &ops[0]);
        }
        return;
    }

    if (!strcmp(base, "inc") || !strcmp(base, "dec")) {
        int ext2 = base[0] == 'd';
        if (n != 1 || !need_size(size, mn)) { if (n != 1) as_error("%s needs one operand", base); return; }
        if (ops[0].kind == OP_REG && size == 4) {
            emit8((ext2 ? 0x48 : 0x40) + ops[0].reg);
            return;
        }
        size_prefix(size);
        emit8(size == 1 ? 0xFE : 0xFF);
        emit_modrm_rm(ext2, &ops[0]);
        return;
    }

    if ((k = find_name(unary_names, base)) >= 0) {
        if (!strcmp(base, "imul") && n >= 2) {
            Operand *src = &ops[n == 3 ? 1 : 0], *dst = &ops[n - 1];
            if (dst->kind != OP_REG) { as_error("imul destination must be a register"); return; }
            if (n == 3 || src->kind == OP_IMM) {
                Operand *imm = &ops[0];
                Operand *s2 = n == 3 ? &ops[1] : dst;
                size_prefix(dst->size);
                if (fits8(&imm->e)) {
                    emit8(0x6B);
                    emit_modrm_rm(dst->reg, s2);
                    emit8(imm->e.val);
                } else {
                    emit8(0x69);
                    emit_modrm_rm(dst->reg, s2);
                    emit_imm(&imm->e, dst->size);
                }
                return;
            }
            size_prefix(dst->size);
            emit8(0x0F);
            emit8(0xAF);
            emit_modrm_rm(dst->reg, src);
            return;
        }
        if (n != 1 || ops[0].kind == OP_IMM || !need_size(size, mn)) {
            if (n != 1) as_error("%s needs one operand", base);
            return;
        }
        size_prefix(size);
        emit8(size == 1 ? 0xF6 : 0xF7);
        emit_modrm_rm(unary_ext[k], &ops[0]);
        return;
    }

    if ((k = find_name(shift_names, base)) >= 0) {
        Operand *cnt = NULL, *dst;
        if (n == 1) dst = &ops[0];
        else if (n == 2) { cnt = &ops[0]; dst = &ops[1]; }
        else { as_error("bad operands for %s", base); return; }
        size = suffix ? suffix : (dst->kind == OP_REG ? dst->size : 0);
        if (!need_size(size, mn)) return;
        size_prefix(size);
        if (!cnt || (cnt->kind == OP_IMM && !cnt->e.sym && cnt->e.val == 1)) {
            emit8(size == 1 ? 0xD0 : 0xD1);
            emit_modrm_rm(shift_ext[k], dst);
        } else if (cnt->kind == OP_REG && cnt->reg == 1 && cnt->size == 1) {
            emit8(size == 1 ? 0xD2 : 0xD3);
            emit_modrm_rm(shift_ext[k], dst);
        } else if (cnt->kind == OP_IMM) {
            emit8(size == 1 ? 0xC0 : 0xC1);
            emit_modrm_rm(shift_ext[k], dst);
            emit_imm(&cnt->e, 1);
        } else {
            as_error("shift count must be an immediate or %%cl");
        }
        return;
    }

    as_error("unknown instruction '%s'", mn);
}

/* ---------------- directives ---------------- */

static char *parse_string(char **pp, int *len)
{
    char *p = skip_ws(*pp);
    if (*p != '"') { as_error("expected a string"); return NULL; }
    p++;
    Buf b = {0};
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            int c = *p++;
            if (c >= '0' && c <= '7') {
                int v = c - '0';
                for (int i = 0; i < 2 && *p >= '0' && *p <= '7'; i++) v = v * 8 + (*p++ - '0');
                c = v;
            } else if (c == 'x') {
                int v = 0;
                while (is_digit_c(*p) || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
                    int d = is_digit_c(*p) ? *p - '0' : (*p | 32) - 'a' + 10;
                    v = v * 16 + d;
                    p++;
                }
                c = v;
            } else if (c == 'n') c = 10;
            else if (c == 't') c = 9;
            else if (c == 'r') c = 13;
            else if (c == 'b') c = 8;
            else if (c == 'f') c = 12;
            else if (c == 'v') c = 11;
            buf_putc(&b, c);
        } else {
            buf_putc(&b, *p++);
        }
    }
    if (*p != '"') { as_error("unterminated string"); return NULL; }
    *pp = p + 1;
    *len = b.len;
    buf_putc(&b, 0);
    return b.data;
}

static void set_align(int a)
{
    if (a <= 0 || (a & (a - 1))) { as_error("alignment must be a power of two"); return; }
    if (a > cur->align) cur->align = a;
    while (cur_offset() % a) emit8(cur->flags & SHF_EXECINSTR ? 0x90 : 0);
}

static void data_directive(char *rest, int size)
{
    char *ops[256];
    int n = split_operands(rest, ops, 256);
    for (int i = 0; i < n; i++) {
        Expr e;
        char *p = ops[i];
        if (!parse_expr(&p, &e)) { as_error("bad expression '%s'", ops[i]); return; }
        if (size == 4) emit_expr32(&e);
        else if (e.sym) as_error("symbol in a %d-byte value", size);
        else if (size == 1) emit8(e.val);
        else emit16(e.val);
    }
}

static int expr_const(char *s, int *v)
{
    Expr e;
    if (!parse_expr(&s, &e) || e.sym) { as_error("expected a constant"); return 0; }
    *v = e.val;
    return 1;
}

static void directive(char *name, char *rest)
{
    if (!strcmp(name, ".text") || !strcmp(name, ".data") || !strcmp(name, ".bss")) {
        cur = get_section(name);
        return;
    }
    if (!strcmp(name, ".section") || !strcmp(name, ".pushsection")) {
        char *ops[4];
        int n = split_operands(rest, ops, 4);
        if (n < 1) { as_error(".section needs a name"); return; }
        char *sname = ops[0];
        if (sname[0] == '"') { int l; sname = parse_string(&sname, &l); if (!sname) return; }
        cur = get_section(sname);
        if (n >= 2) {
            int l;
            char *p = ops[1];
            char *fl = parse_string(&p, &l);
            if (fl) {
                int f = 0;
                if (strchr(fl, 'a')) f |= SHF_ALLOC;
                if (strchr(fl, 'w')) f |= SHF_WRITE;
                if (strchr(fl, 'x')) f |= SHF_EXECINSTR;
                cur->flags = f;
            }
        }
        if (n >= 3 && strstr(ops[2], "nobits")) cur->is_bss = 1;
        return;
    }
    if (!strcmp(name, ".globl") || !strcmp(name, ".global") || !strcmp(name, ".weak")) {
        char *ops[64];
        int n = split_operands(rest, ops, 64);
        for (int i = 0; i < n; i++) {
            Sym *s = get_sym(ops[i]);
            s->global = 1;
            if (name[1] == 'w') s->weak = 1;
        }
        return;
    }
    if (!strcmp(name, ".local")) return;
    if (!strcmp(name, ".byte")) { data_directive(rest, 1); return; }
    if (!strcmp(name, ".short") || !strcmp(name, ".word") || !strcmp(name, ".value") || !strcmp(name, ".hword")) {
        data_directive(rest, 2);
        return;
    }
    if (!strcmp(name, ".long") || !strcmp(name, ".int")) { data_directive(rest, 4); return; }
    if (!strcmp(name, ".ascii") || !strcmp(name, ".asciz") || !strcmp(name, ".string")) {
        char *p = rest;
        for (;;) {
            int len;
            char *s = parse_string(&p, &len);
            if (!s) return;
            for (int i = 0; i < len; i++) emit8(s[i]);
            if (name[2] != 's' || name[3] == 'c' ? strcmp(name, ".ascii") != 0 : 0) emit8(0);
            p = skip_ws(p);
            if (*p != ',') break;
            p++;
        }
        return;
    }
    if (!strcmp(name, ".zero") || !strcmp(name, ".skip") || !strcmp(name, ".space")) {
        char *ops[2];
        int n = split_operands(rest, ops, 2), cnt = 0, fill = 0;
        if (n < 1 || !expr_const(ops[0], &cnt)) return;
        if (n == 2 && !expr_const(ops[1], &fill)) return;
        if (cur->is_bss && !fill) { cur->bss_size += cnt; return; }
        for (int i = 0; i < cnt; i++) emit8(fill);
        return;
    }
    if (!strcmp(name, ".align") || !strcmp(name, ".balign") || !strcmp(name, ".p2align")) {
        char *ops[3];
        int n = split_operands(rest, ops, 3), a;
        if (n < 1 || !expr_const(ops[0], &a)) return;
        if (name[1] == 'p') a = 1 << a;
        set_align(a);
        return;
    }
    if (!strcmp(name, ".comm") || !strcmp(name, ".lcomm")) {
        char *ops[3];
        int n = split_operands(rest, ops, 3), size = 0, align = 4;
        if (n < 2 || !expr_const(ops[1], &size)) return;
        if (n == 3 && !expr_const(ops[2], &align)) return;
        if (name[1] == 'l') {
            Section *save = cur;
            cur = get_section(".bss");
            set_align(align);
            define_label(ops[0]);
            cur->bss_size += size;
            cur = save;
            return;
        }
        Sym *s = get_sym(ops[0]);
        s->global = 1;
        if (size > s->common_size) s->common_size = size;
        s->common_align = align;
        return;
    }
    if (!strcmp(name, ".set") || !strcmp(name, ".equ")) {
        char *ops[2];
        int v;
        if (split_operands(rest, ops, 2) != 2 || !expr_const(ops[1], &v)) return;
        Sym *s = get_sym(ops[0]);
        s->is_equ = 1;
        s->value = v;
        return;
    }
    /* ignored: debug info and metadata */
    if (!strcmp(name, ".file") || !strcmp(name, ".ident") || !strcmp(name, ".type") || !strcmp(name, ".size") ||
        !strcmp(name, ".loc") || !strncmp(name, ".cfi_", 5) || !strcmp(name, ".code32") ||
        !strcmp(name, ".popsection") || !strcmp(name, ".previous") || !strcmp(name, ".intel_syntax") ||
        !strcmp(name, ".att_syntax") || !strcmp(name, ".hidden") || !strcmp(name, ".protected") ||
        !strcmp(name, ".end"))
        return;
    as_error("unknown directive '%s'", name);
}

/* ---------------- statements ---------------- */

static void statement(char *s)
{
    char *p = skip_ws(s);
    for (;;) {
        /* labels: name: or N: */
        char *q = p;
        if (is_digit_c(*q)) {
            while (is_digit_c(*q)) q++;
            if (*q == ':' && q - p == 1) {
                int n = *p - '0';
                numlabel_count[n]++;
                define_label(numlabel_name(n, numlabel_count[n]));
                p = skip_ws(q + 1);
                continue;
            }
        } else if (is_sym_start(*q)) {
            while (is_sym_char(*q)) q++;
            char *after = skip_ws(q);
            if (*after == ':') {
                char *name = xstrndup(p, (int)(q - p));
                define_label(name);
                p = skip_ws(after + 1);
                continue;
            }
        }
        break;
    }
    if (!*p) return;

    char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    char *word = xstrndup(start, (int)(p - start));
    for (char *c = word; *c; c++)
        if (*c >= 'A' && *c <= 'Z') *c += 32;
    p = skip_ws(p);

    if (word[0] == '.') {
        directive(word, p);
        return;
    }
    if (!strcmp(word, "rep") || !strcmp(word, "repe") || !strcmp(word, "repz") ||
        !strcmp(word, "repne") || !strcmp(word, "repnz") || !strcmp(word, "lock")) {
        emit8(!strcmp(word, "lock") ? 0xF0 : (!strcmp(word, "repne") || !strcmp(word, "repnz")) ? 0xF2 : 0xF3);
        if (*p) statement(p);
        return;
    }
    assemble_insn(word, p);
}

/* Strip comments, then run each ';'-separated statement. */
static void assemble_line(char *line)
{
    char *p = line;
    int in_str = 0;
    char *stmt = line;
    for (; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) p++;
            else if (*p == '"') in_str = 0;
            continue;
        }
        if (*p == '"') { in_str = 1; continue; }
        if (*p == '\'' && p[1]) { p++; if (*p == '\\' && p[1]) p++; continue; }
        if (*p == '#') { *p = 0; break; }
        if (*p == ';') {
            *p = 0;
            statement(stmt);
            stmt = p + 1;
        }
    }
    statement(stmt);
}

static void strip_block_comments(char *s)
{
    char *w = s;
    int in_str = 0;
    while (*s) {
        if (in_str) {
            if (*s == '\\' && s[1]) { *w++ = *s++; *w++ = *s++; continue; }
            if (*s == '"') in_str = 0;
            *w++ = *s++;
            continue;
        }
        if (*s == '"') { in_str = 1; *w++ = *s++; continue; }
        if (s[0] == '/' && s[1] == '*') {
            s += 2;
            while (*s && !(s[0] == '*' && s[1] == '/')) {
                if (*s == '\n') *w++ = '\n';
                s++;
            }
            if (*s) s += 2;
            *w++ = ' ';
            continue;
        }
        if (s[0] == '/' && s[1] == '/') {
            while (*s && *s != '\n') s++;
            continue;
        }
        *w++ = *s++;
    }
    *w = 0;
}

/* ---------------- ELF output ---------------- */

static void add_rel(Section *s, int offset, Sym *sym, Section *target, int type)
{
    if (s->nrels == s->relcap) {
        s->relcap = s->relcap ? s->relcap * 2 : 16;
        s->rels = xrealloc(s->rels, sizeof(ARel) * s->relcap);
    }
    ARel *r = &s->rels[s->nrels++];
    r->offset = offset;
    r->sym = sym;
    r->sec = target;
    r->type = type;
}

static void resolve_fixups(void)
{
    for (Fixup *f = fixups; f; f = f->next) {
        as_line = f->line;
        Sym *s = f->sym;
        char *field = f->sec->data.data + f->offset;
        int defined = s->defined && !s->is_equ;
        if (defined && !s->global && is_local_name(s->name) == 0 && 0) { }
        if (f->pcrel) {
            if (defined && s->sec == f->sec && !s->weak) {
                put_u32(field, (unsigned)(s->value + f->val - (f->offset + 4)));
            } else if (defined && !s->global) {
                put_u32(field, (unsigned)(s->value + f->val - 4));
                add_rel(f->sec, f->offset, NULL, s->sec, R_386_PC32);
            } else {
                put_u32(field, (unsigned)(f->val - 4));
                add_rel(f->sec, f->offset, s, NULL, R_386_PC32);
            }
        } else {
            if (defined && !s->global) {
                put_u32(field, (unsigned)(s->value + f->val));
                add_rel(f->sec, f->offset, NULL, s->sec, R_386_32);
            } else {
                put_u32(field, (unsigned)f->val);
                add_rel(f->sec, f->offset, s, NULL, R_386_32);
            }
        }
        if (!s->defined && !s->global && !s->common_size) {
            if (is_local_name(s->name)) {
                if (!strncmp(s->name, ".L.num.", 7)) as_error("undefined local label");
                else as_error("undefined local symbol '%s'", s->name);
            }
            s->global = 1;   /* undefined symbols are external */
        }
    }
}

static int strtab_add(Buf *b, const char *s)
{
    int off = b->len;
    buf_puts(b, s);
    buf_putc(b, 0);
    return off;
}

static void write_shdr(Buf *o, int name, int type, int flags, int off, int size, int link, int info, int align, int entsize)
{
    buf_u32(o, name);
    buf_u32(o, type);
    buf_u32(o, flags);
    buf_u32(o, 0);
    buf_u32(o, off);
    buf_u32(o, size);
    buf_u32(o, link);
    buf_u32(o, info);
    buf_u32(o, align);
    buf_u32(o, entsize);
}

static void write_object(Buf *o)
{
    int nsec = 0;
    for (Section *s = sections; s; s = s->next) s->index = ++nsec;

    /* symbol table */
    Buf symtab_b = {0}, strtab_b = {0};
    strtab_add(&strtab_b, "");
    int nsyms = 0;
    buf_zero(&symtab_b, 16);
    nsyms++;
    for (Section *s = sections; s; s = s->next) {
        s->sym_index = nsyms++;
        buf_u32(&symtab_b, 0);
        buf_u32(&symtab_b, 0);
        buf_u32(&symtab_b, 0);
        buf_u8(&symtab_b, 3);            /* STB_LOCAL, STT_SECTION */
        buf_u8(&symtab_b, 0);
        buf_u16(&symtab_b, s->index);
    }
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            /* sh_info of .symtab: index of the first global */
        }
        for (Sym *s = sym_list; s; s = s->next) {
            if (s->is_equ) continue;
            int global = s->global || s->weak || s->common_size;
            if (pass == 0) {
                if (global || !s->defined || is_local_name(s->name)) continue;
            } else {
                if (!global) continue;
                if (!s->defined && !s->referenced && !s->common_size && !s->global) continue;
            }
            s->index = nsyms++;
            buf_u32(&symtab_b, strtab_add(&strtab_b, s->name));
            if (s->common_size && !s->defined) {
                buf_u32(&symtab_b, s->common_align);
                buf_u32(&symtab_b, s->common_size);
                buf_u8(&symtab_b, (1 << 4) | 1);   /* GLOBAL, OBJECT */
                buf_u8(&symtab_b, 0);
                buf_u16(&symtab_b, 0xFFF2);       /* SHN_COMMON */
                continue;
            }
            buf_u32(&symtab_b, s->defined ? s->value : 0);
            buf_u32(&symtab_b, 0);
            int bind = pass == 0 ? 0 : (s->weak ? 2 : 1);
            buf_u8(&symtab_b, bind << 4);
            buf_u8(&symtab_b, 0);
            buf_u16(&symtab_b, s->defined ? s->sec->index : 0);
        }
        if (pass == 0) {
            /* remember where locals end */
            static int dummy;
            dummy = nsyms;
            (void)dummy;
        }
    }
    int first_global = 0;
    {
        /* recount: section syms + locals come before globals */
        first_global = 1;
        for (Section *s = sections; s; s = s->next) first_global++;
        for (Sym *s = sym_list; s; s = s->next) {
            if (s->is_equ) continue;
            int global = s->global || s->weak || s->common_size;
            if (!global && s->defined && !is_local_name(s->name)) first_global++;
        }
    }

    /* relocation sections */
    Buf *relbufs = xcalloc(sizeof(Buf) * (nsec + 1));
    int nrelsec = 0;
    for (Section *s = sections; s; s = s->next) {
        if (!s->nrels) continue;
        nrelsec++;
        for (int i = 0; i < s->nrels; i++) {
            ARel *r = &s->rels[i];
            int symidx = r->sym ? r->sym->index : r->sec->sym_index;
            buf_u32(&relbufs[s->index], r->offset);
            buf_u32(&relbufs[s->index], ((unsigned)symidx << 8) | (unsigned)r->type);
        }
    }

    /* section names */
    Buf shstr = {0};
    strtab_add(&shstr, "");
    int *name_off = xcalloc(sizeof(int) * (nsec + 1));
    int *relname_off = xcalloc(sizeof(int) * (nsec + 1));
    for (Section *s = sections; s; s = s->next) {
        name_off[s->index] = strtab_add(&shstr, s->name);
        if (s->nrels) relname_off[s->index] = strtab_add(&shstr, format(".rel%s", s->name));
    }
    int symtab_name = strtab_add(&shstr, ".symtab");
    int strtab_name = strtab_add(&shstr, ".strtab");
    int shstr_name = strtab_add(&shstr, ".shstrtab");

    int total_sec = 1 + nsec + nrelsec + 3;
    int symtab_idx = 1 + nsec + nrelsec;

    /* layout: header, section data, then the section header table */
    buf_zero(o, 52);
    int *data_off = xcalloc(sizeof(int) * (nsec + 1));
    int *rel_off = xcalloc(sizeof(int) * (nsec + 1));
    for (Section *s = sections; s; s = s->next) {
        buf_align(o, s->align > 4 ? s->align : 4);
        data_off[s->index] = o->len;
        if (!s->is_bss) buf_write(o, s->data.data, s->data.len);
    }
    for (Section *s = sections; s; s = s->next) {
        if (!s->nrels) continue;
        buf_align(o, 4);
        rel_off[s->index] = o->len;
        buf_write(o, relbufs[s->index].data, relbufs[s->index].len);
    }
    buf_align(o, 4);
    int symtab_off = o->len;
    buf_write(o, symtab_b.data, symtab_b.len);
    int strtab_off = o->len;
    buf_write(o, strtab_b.data, strtab_b.len);
    int shstr_off = o->len;
    buf_write(o, shstr.data, shstr.len);
    buf_align(o, 4);
    int shoff = o->len;

    write_shdr(o, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    for (Section *s = sections; s; s = s->next) {
        write_shdr(o, name_off[s->index], s->is_bss ? 8 : 1, s->flags, data_off[s->index],
                   s->is_bss ? s->bss_size : s->data.len, 0, 0, s->align, 0);
    }
    for (Section *s = sections; s; s = s->next) {
        if (!s->nrels) continue;
        write_shdr(o, relname_off[s->index], 9, 0, rel_off[s->index], relbufs[s->index].len,
                   symtab_idx, s->index, 4, 8);
    }
    write_shdr(o, symtab_name, 2, 0, symtab_off, symtab_b.len, symtab_idx + 1, first_global, 4, 16);
    write_shdr(o, strtab_name, 3, 0, strtab_off, strtab_b.len, 0, 0, 1, 0);
    write_shdr(o, shstr_name, 3, 0, shstr_off, shstr.len, 0, 0, 1, 0);

    /* ELF header */
    char *h = o->data;
    memset(h, 0, 52);
    memcpy(h, "\x7f" "ELF", 4);
    h[4] = 1;   /* ELFCLASS32 */
    h[5] = 1;   /* little endian */
    h[6] = 1;   /* version */
    put_u16(h + 16, 1);      /* ET_REL */
    put_u16(h + 18, 3);      /* EM_386 */
    put_u32(h + 20, 1);
    put_u32(h + 32, shoff);
    put_u16(h + 40, 52);
    put_u16(h + 46, 40);
    put_u16(h + 48, total_sec);
    put_u16(h + 50, total_sec - 1);
}

static void reset_state(void)
{
    sections = sections_tail = NULL;
    memset(&symtab, 0, sizeof symtab);
    sym_list = sym_tail = NULL;
    fixups = NULL;
    memset(numlabel_count, 0, sizeof numlabel_count);
    as_errors = 0;
}

int assemble(const char *name, char *src, Buf *out)
{
    reset_state();
    as_file = name;
    get_section(".text");
    get_section(".data");
    get_section(".bss");
    cur = get_section(".text");

    strip_block_comments(src);
    as_line = 0;
    char *p = src;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        as_line++;
        assemble_line(p);
        if (!nl) break;
        p = nl + 1;
    }
    resolve_fixups();
    if (as_errors) return 1;
    write_object(out);
    return 0;
}

int as_main(int argc, char **argv)
{
    progname = "as";
    char *output = "a.out";
    char *input = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) output = argv[++i];
        else if (!strcmp(argv[i], "--32") || !strcmp(argv[i], "-Qy") || !strncmp(argv[i], "--", 2)) continue;
        else if (argv[i][0] == '-' && argv[i][1]) fatal("unknown option: %s", argv[i]);
        else if (input) fatal("only one input file is supported");
        else input = argv[i];
    }
    if (!input) {
        fprintf(stderr, "usage: as [-o output.o] input.s\n");
        return 1;
    }
    char *data;
    int len;
    if (read_file(input, &data, &len) < 0) fatal("%s: cannot open", input);
    Buf obj = {0};
    if (assemble(input, data, &obj) != 0) return 1;
    if (write_file(output, obj.data, obj.len) < 0) fatal("%s: cannot write", output);
    return 0;
}
