/* Tokenizer and C preprocessor (token based, with hidesets). */
#include "cc.h"

StrList include_paths;
StrList sys_include_paths;
int cpp_asm_mode;

static SrcFile **all_files;
static int nfiles;

/* ======================================================================
 * Diagnostics
 * ====================================================================== */

static void verror_at(SrcFile *file, int line, const char *kind, const char *fmt, va_list ap)
{
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, ap);
    fprintf(stderr, "%s:%d: %s: %s\n", file ? file->name : "?", line, kind, msg);
}

void error_tok(Token *tok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    verror_at(tok->file, tok->line, "error", fmt, ap);
    va_end(ap);
    for (Token *o = tok->origin; o; o = o->origin)
        fprintf(stderr, "%s:%d: note: in expansion of macro here\n", o->file ? o->file->name : "?", o->line);
    exit(1);
}

void warn_tok(Token *tok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    verror_at(tok->file, tok->line, "warning", fmt, ap);
    va_end(ap);
}

int tok_equal(Token *tok, const char *s)
{
    int n = strlen(s);
    return tok->len == n && !memcmp(tok->loc, s, n) && tok->kind != TK_STR && tok->kind != TK_CHAR;
}

Token *tok_skip(Token *tok, const char *s)
{
    if (!tok_equal(tok, s)) error_tok(tok, "expected '%s'", s);
    return tok->next;
}

int tok_consume(Token **rest, Token *tok, const char *s)
{
    if (tok_equal(tok, s)) { *rest = tok->next; return 1; }
    *rest = tok;
    return 0;
}

/* ======================================================================
 * Tokenizer
 * ====================================================================== */

static SrcFile *cur_file;
static int cur_line;
static int at_bol;
static int has_space;

static Token *new_token(TokenKind kind, char *start, char *end)
{
    Token *t = xcalloc(sizeof(Token));
    t->kind = kind;
    t->loc = start;
    t->len = (int)(end - start);
    t->file = cur_file;
    t->line = cur_line;
    t->at_bol = at_bol;
    t->has_space = has_space;
    at_bol = has_space = 0;
    return t;
}

static int is_ident1(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident2(int c)
{
    return is_ident1(c) || (c >= '0' && c <= '9');
}

static int is_digit(int c) { return c >= '0' && c <= '9'; }

static int from_hex(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

static int is_hex(int c)
{
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static const char *puncts[] = {
    "<<=", ">>=", "...", "==", "!=", "<=", ">=", "->", "++", "--", "<<", ">>",
    "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "&&", "||", "##", NULL
};

static int read_punct(char *p)
{
    for (int i = 0; puncts[i]; i++) {
        int n = strlen(puncts[i]);
        if (!strncmp(p, puncts[i], n)) return n;
    }
    return 1;
}

static int read_escape(char **new_pos, char *p)
{
    if (*p >= '0' && *p <= '7') {
        int c = *p++ - '0';
        if (*p >= '0' && *p <= '7') {
            c = (c << 3) + (*p++ - '0');
            if (*p >= '0' && *p <= '7') c = (c << 3) + (*p++ - '0');
        }
        *new_pos = p;
        return c;
    }
    if (*p == 'x') {
        p++;
        if (!is_hex(*p)) fatal("%s:%d: invalid hex escape sequence", cur_file->name, cur_line);
        int c = 0;
        for (; is_hex(*p); p++) c = (c << 4) + from_hex(*p);
        *new_pos = p;
        return c;
    }
    *new_pos = p + 1;
    switch (*p) {
    case 'a': return 7;
    case 'b': return 8;
    case 't': return 9;
    case 'n': return 10;
    case 'v': return 11;
    case 'f': return 12;
    case 'r': return 13;
    case 'e': return 27;
    default: return *p;
    }
}

static char *string_literal_end(char *p)
{
    char *start = p;
    for (; *p != '"'; p++) {
        if (*p == '\n' || *p == 0) {
            cur_line = cur_line;
            fatal("%s:%d: unclosed string literal", cur_file->name, cur_line);
        }
        if (*p == '\\') p++;
    }
    (void)start;
    return p;
}

static Token *read_string_literal(char *start)
{
    char *end = string_literal_end(start + 1);
    char *buf = xcalloc((int)(end - start));
    int len = 0;
    for (char *p = start + 1; p < end;) {
        if (*p == '\\') buf[len++] = (char)read_escape(&p, p + 1);
        else buf[len++] = *p++;
    }
    Token *tok = new_token(TK_STR, start, end + 1);
    tok->str = buf;
    tok->str_len = len + 1;
    return tok;
}

static Token *read_char_literal(char *start)
{
    char *p = start + 1;
    if (*p == 0 || *p == '\n') fatal("%s:%d: unclosed char literal", cur_file->name, cur_line);
    int val = 0, n = 0;
    while (*p != '\'') {
        if (*p == 0 || *p == '\n') fatal("%s:%d: unclosed char literal", cur_file->name, cur_line);
        int c;
        if (*p == '\\') c = read_escape(&p, p + 1);
        else c = (unsigned char)*p++;
        val = n ? (int)(((unsigned)val << 8) | (c & 0xff)) : c;
        n++;
    }
    if (n == 1) val = (signed char)val;   /* plain char is signed */
    Token *tok = new_token(TK_CHAR, start, p + 1);
    tok->val = val;
    return tok;
}

/* Remove backslash-newline pairs, keeping the line count intact. */
static void remove_backslash_newline(char *p)
{
    int i = 0, j = 0, n = 0;
    while (p[i]) {
        if (p[i] == '\\' && p[i + 1] == '\n') { i += 2; n++; }
        else if (p[i] == '\n') {
            p[j++] = p[i++];
            for (; n > 0; n--) p[j++] = '\n';
        } else p[j++] = p[i++];
    }
    for (; n > 0; n--) p[j++] = '\n';
    p[j] = 0;
}

static void canonicalize_newlines(char *p)
{
    int i = 0, j = 0;
    while (p[i]) {
        if (p[i] == '\r' && p[i + 1] == '\n') { i += 2; p[j++] = '\n'; }
        else if (p[i] == '\r') { i++; p[j++] = '\n'; }
        else p[j++] = p[i++];
    }
    p[j] = 0;
}

static Token *tokenize(SrcFile *file)
{
    cur_file = file;
    cur_line = 1;
    char *p = file->contents;
    Token head = {0};
    Token *cur = &head;
    at_bol = 1;
    has_space = 0;

    while (*p) {
        if (p[0] == '/' && p[1] == '/') {
            p += 2;
            while (*p && *p != '\n') p++;
            has_space = 1;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            char *q = strstr(p + 2, "*/");
            if (!q) fatal("%s:%d: unclosed block comment", file->name, cur_line);
            for (char *r = p; r < q; r++) if (*r == '\n') cur_line++;
            p = q + 2;
            has_space = 1;
            continue;
        }
        if (*p == '\n') {
            p++;
            cur_line++;
            at_bol = 1;
            has_space = 0;
            continue;
        }
        if (*p == ' ' || *p == '\t' || *p == '\f' || *p == '\v') {
            p++;
            has_space = 1;
            continue;
        }
        /* pp-number */
        if (is_digit(*p) || (*p == '.' && is_digit(p[1]))) {
            char *q = p++;
            for (;;) {
                if (p[0] && p[1] && strchr("eEpP", p[0]) && strchr("+-", p[1])) p += 2;
                else if (is_ident2(*p) || *p == '.') p++;
                else break;
            }
            cur = cur->next = new_token(TK_PPNUM, q, p);
            continue;
        }
        if (*p == '"') {
            cur = cur->next = read_string_literal(p);
            p += cur->len;
            continue;
        }
        if (*p == '\'') {
            char *q = p + 1;
            int ok = 0;
            /* in assembler mode a lone quote is just punctuation */
            if (cpp_asm_mode) {
                while (*q && *q != '\n' && *q != '\'') { if (*q == '\\' && q[1]) q++; q++; }
                ok = *q == '\'';
                if (!ok) { cur = cur->next = new_token(TK_PUNCT, p, p + 1); p++; continue; }
            }
            cur = cur->next = read_char_literal(p);
            p += cur->len;
            continue;
        }
        if (is_ident1(*p)) {
            char *q = p++;
            while (is_ident2(*p)) p++;
            cur = cur->next = new_token(TK_IDENT, q, p);
            continue;
        }
        int n = read_punct(p);
        cur = cur->next = new_token(TK_PUNCT, p, p + n);
        p += n;
    }
    cur = cur->next = new_token(TK_EOF, p, p);
    cur->at_bol = 1;
    return head.next;
}

static SrcFile *new_file(char *name, char *contents)
{
    SrcFile *f = xcalloc(sizeof(SrcFile));
    f->name = name;
    f->contents = contents;
    f->index = nfiles;
    all_files = xrealloc(all_files, sizeof(SrcFile *) * (nfiles + 1));
    all_files[nfiles++] = f;
    return f;
}

Token *tokenize_string(char *name, char *text)
{
    canonicalize_newlines(text);
    remove_backslash_newline(text);
    return tokenize(new_file(name, text));
}

Token *tokenize_file(const char *path)
{
    char *data;
    int len;
    if (read_file(path, &data, &len) < 0) return NULL;
    (void)len;
    return tokenize_string(xstrdup(path), data);
}

/* ======================================================================
 * Preprocessor
 * ====================================================================== */

struct Hideset {
    Hideset *next;
    char *name;
};

typedef struct MacroParam MacroParam;
struct MacroParam {
    MacroParam *next;
    char *name;
};

typedef struct MacroArg MacroArg;
struct MacroArg {
    MacroArg *next;
    char *name;
    int is_va_args;
    Token *tok;
};

typedef Token *macro_handler_fn(Token *);

typedef struct {
    char *name;
    int is_objlike;
    MacroParam *params;
    char *va_args_name;
    Token *body;
    macro_handler_fn *handler;
} Macro;

typedef struct CondIncl CondIncl;
struct CondIncl {
    CondIncl *next;
    int ctx;            /* 0 then, 1 elif, 2 else */
    Token *tok;
    int included;
};

static Map macros;
static CondIncl *cond_incl;
static Map pragma_once;

static Token *preprocess2(Token *tok);

static int is_hash(Token *tok)
{
    return tok->at_bol && tok_equal(tok, "#");
}

static Token *skip_line(Token *tok)
{
    if (tok->at_bol) return tok;
    if (!cpp_asm_mode) warn_tok(tok, "extra token");
    while (!tok->at_bol) tok = tok->next;
    return tok;
}

static Token *copy_token(Token *tok)
{
    Token *t = xmalloc(sizeof(Token));
    *t = *tok;
    t->next = NULL;
    return t;
}

static Token *new_eof(Token *tok)
{
    Token *t = copy_token(tok);
    t->kind = TK_EOF;
    t->len = 0;
    return t;
}

static Hideset *new_hideset(char *name)
{
    Hideset *hs = xcalloc(sizeof(Hideset));
    hs->name = name;
    return hs;
}

static Hideset *hideset_union(Hideset *a, Hideset *b)
{
    Hideset head = {0};
    Hideset *cur = &head;
    for (; a; a = a->next) cur = cur->next = new_hideset(a->name);
    cur->next = b;
    return head.next;
}

static int hideset_contains(Hideset *hs, char *s, int len)
{
    for (; hs; hs = hs->next)
        if ((int)strlen(hs->name) == len && !strncmp(hs->name, s, len)) return 1;
    return 0;
}

static Hideset *hideset_intersection(Hideset *a, Hideset *b)
{
    Hideset head = {0};
    Hideset *cur = &head;
    for (; a; a = a->next)
        if (hideset_contains(b, a->name, strlen(a->name))) cur = cur->next = new_hideset(a->name);
    return head.next;
}

static Token *add_hideset(Token *tok, Hideset *hs)
{
    Token head = {0};
    Token *cur = &head;
    for (; tok; tok = tok->next) {
        Token *t = copy_token(tok);
        t->hideset = hideset_union(t->hideset, hs);
        cur = cur->next = t;
    }
    return head.next;
}

/* Append tok2 to the end of a copy of tok1. */
static Token *append(Token *tok1, Token *tok2)
{
    if (tok1->kind == TK_EOF) return tok2;
    Token head = {0};
    Token *cur = &head;
    for (; tok1->kind != TK_EOF; tok1 = tok1->next) cur = cur->next = copy_token(tok1);
    cur->next = tok2;
    return head.next;
}

static Token *skip_cond_incl2(Token *tok)
{
    while (tok->kind != TK_EOF) {
        if (is_hash(tok) && (tok_equal(tok->next, "if") || tok_equal(tok->next, "ifdef") ||
                             tok_equal(tok->next, "ifndef"))) {
            tok = skip_cond_incl2(tok->next->next);
            continue;
        }
        if (is_hash(tok) && tok_equal(tok->next, "endif")) return tok->next->next;
        tok = tok->next;
    }
    return tok;
}

/* Skip until the next #else/#elif/#endif at this nesting level. */
static Token *skip_cond_incl(Token *tok)
{
    while (tok->kind != TK_EOF) {
        if (is_hash(tok) && (tok_equal(tok->next, "if") || tok_equal(tok->next, "ifdef") ||
                             tok_equal(tok->next, "ifndef"))) {
            tok = skip_cond_incl2(tok->next->next);
            continue;
        }
        if (is_hash(tok) && (tok_equal(tok->next, "elif") || tok_equal(tok->next, "else") ||
                             tok_equal(tok->next, "endif")))
            break;
        tok = tok->next;
    }
    return tok;
}

static char *quote_string(const char *str)
{
    int n = 3;
    for (int i = 0; str[i]; i++) n += (str[i] == '\\' || str[i] == '"') ? 2 : 1;
    char *buf = xmalloc(n);
    int pos = 0;
    buf[pos++] = '"';
    for (int i = 0; str[i]; i++) {
        if (str[i] == '\\' || str[i] == '"') buf[pos++] = '\\';
        buf[pos++] = str[i];
    }
    buf[pos++] = '"';
    buf[pos] = 0;
    return buf;
}

static Token *new_str_token(const char *str, Token *tmpl)
{
    char *q = quote_string(str);
    Token *t = tokenize(new_file(tmpl->file ? tmpl->file->name : "<built-in>", q));
    t->file = tmpl->file;
    t->line = tmpl->line;
    return t;
}

static Token *new_num_token(int val, Token *tmpl)
{
    char *buf = format("%d\n", val);
    Token *t = tokenize(new_file(tmpl->file ? tmpl->file->name : "<built-in>", buf));
    t->file = tmpl->file;
    t->line = tmpl->line;
    return t;
}

/* Copy all tokens until the end of the line, terminated by EOF. */
static Token *copy_line(Token **rest, Token *tok)
{
    Token head = {0};
    Token *cur = &head;
    for (; !tok->at_bol; tok = tok->next) cur = cur->next = copy_token(tok);
    cur->next = new_eof(tok);
    *rest = tok;
    return head.next;
}

/* Concatenate token texts, with a space where the source had one. */
static char *join_tokens(Token *tok, Token *end)
{
    int len = 1;
    for (Token *t = tok; t != end && t->kind != TK_EOF; t = t->next) {
        if (t != tok && t->has_space) len++;
        len += t->len;
    }
    char *buf = xmalloc(len);
    int pos = 0;
    for (Token *t = tok; t != end && t->kind != TK_EOF; t = t->next) {
        if (t != tok && t->has_space) buf[pos++] = ' ';
        memcpy(buf + pos, t->loc, t->len);
        pos += t->len;
    }
    buf[pos] = 0;
    return buf;
}

static Token *stringize(Token *hash, Token *arg)
{
    char *s = join_tokens(arg, NULL);
    return new_str_token(s, hash);
}

/* ---- #if expressions ---- */

static int pp_number_value(Token *tok, int *is_unsigned);

typedef struct {
    Token *tok;
} CExpr;

static int cexpr_cond(CExpr *e);

static int cexpr_primary(CExpr *e)
{
    Token *tok = e->tok;
    if (tok_equal(tok, "(")) {
        e->tok = tok->next;
        int v = cexpr_cond(e);
        e->tok = tok_skip(e->tok, ")");
        return v;
    }
    if (tok->kind == TK_PPNUM) {
        int u;
        e->tok = tok->next;
        return pp_number_value(tok, &u);
    }
    if (tok->kind == TK_CHAR) { e->tok = tok->next; return tok->val; }
    if (tok->kind == TK_IDENT) { e->tok = tok->next; return 0; }
    error_tok(tok, "invalid expression in #if");
    return 0;
}

static int cexpr_unary(CExpr *e)
{
    if (tok_equal(e->tok, "-")) { e->tok = e->tok->next; return -cexpr_unary(e); }
    if (tok_equal(e->tok, "+")) { e->tok = e->tok->next; return cexpr_unary(e); }
    if (tok_equal(e->tok, "!")) { e->tok = e->tok->next; return !cexpr_unary(e); }
    if (tok_equal(e->tok, "~")) { e->tok = e->tok->next; return ~cexpr_unary(e); }
    return cexpr_primary(e);
}

static int binop_prec(Token *tok)
{
    static const char *ops[] = {
        "*", "/", "%", "+", "-", "<<", ">>", "<", "<=", ">", ">=", "==", "!=",
        "&", "^", "|", "&&", "||", NULL
    };
    static const int prec[] = { 10, 10, 10, 9, 9, 8, 8, 7, 7, 7, 7, 6, 6, 5, 4, 3, 2, 1 };
    if (tok->kind != TK_PUNCT) return -1;
    for (int i = 0; ops[i]; i++)
        if (tok_equal(tok, ops[i])) return prec[i];
    return -1;
}

static int cexpr_binary(CExpr *e, int min_prec)
{
    int lhs = cexpr_unary(e);
    for (;;) {
        Token *op = e->tok;
        int p = binop_prec(op);
        if (p < min_prec) return lhs;
        e->tok = op->next;
        int rhs = cexpr_binary(e, p + 1);
        if (tok_equal(op, "*")) lhs = (int)((unsigned)lhs * (unsigned)rhs);
        else if (tok_equal(op, "/")) { if (!rhs) error_tok(op, "division by zero"); lhs = lhs / rhs; }
        else if (tok_equal(op, "%")) { if (!rhs) error_tok(op, "division by zero"); lhs = lhs % rhs; }
        else if (tok_equal(op, "+")) lhs = (int)((unsigned)lhs + (unsigned)rhs);
        else if (tok_equal(op, "-")) lhs = (int)((unsigned)lhs - (unsigned)rhs);
        else if (tok_equal(op, "<<")) lhs = (int)((unsigned)lhs << (rhs & 31));
        else if (tok_equal(op, ">>")) lhs = lhs >> (rhs & 31);
        else if (tok_equal(op, "<")) lhs = lhs < rhs;
        else if (tok_equal(op, "<=")) lhs = lhs <= rhs;
        else if (tok_equal(op, ">")) lhs = lhs > rhs;
        else if (tok_equal(op, ">=")) lhs = lhs >= rhs;
        else if (tok_equal(op, "==")) lhs = lhs == rhs;
        else if (tok_equal(op, "!=")) lhs = lhs != rhs;
        else if (tok_equal(op, "&")) lhs = lhs & rhs;
        else if (tok_equal(op, "^")) lhs = lhs ^ rhs;
        else if (tok_equal(op, "|")) lhs = lhs | rhs;
        else if (tok_equal(op, "&&")) lhs = lhs && rhs;
        else if (tok_equal(op, "||")) lhs = lhs || rhs;
    }
}

static int cexpr_cond(CExpr *e)
{
    int c = cexpr_binary(e, 1);
    if (!tok_equal(e->tok, "?")) return c;
    e->tok = e->tok->next;
    int a = cexpr_cond(e);
    e->tok = tok_skip(e->tok, ":");
    int b = cexpr_cond(e);
    return c ? a : b;
}

static Macro *find_macro(Token *tok)
{
    if (tok->kind != TK_IDENT) return NULL;
    return map_getn(&macros, tok->loc, tok->len);
}

/* Read a #if/#elif expression and evaluate it. */
static int eval_const_expr(Token **rest, Token *tok)
{
    Token *start = tok;
    Token *expr = copy_line(rest, tok->next);

    /* replace defined(X) with 0/1 before expansion */
    Token head = {0};
    Token *cur = &head;
    for (Token *t = expr; t->kind != TK_EOF;) {
        if (tok_equal(t, "defined")) {
            Token *s = t;
            int paren = tok_consume(&t, t->next, "(");
            if (t->kind != TK_IDENT) error_tok(s, "macro name must be an identifier");
            Macro *m = find_macro(t);
            t = t->next;
            if (paren) t = tok_skip(t, ")");
            cur = cur->next = new_num_token(m ? 1 : 0, s);
            continue;
        }
        cur = cur->next = t;
        t = t->next;
    }
    cur->next = new_eof(start);
    for (Token *t = head.next; t && t->kind != TK_EOF; t = t->next) t->at_bol = 0;

    Token *expanded = preprocess2(head.next);
    if (expanded->kind == TK_EOF) error_tok(start, "no expression");
    CExpr e;
    e.tok = expanded;
    int v = cexpr_cond(&e);
    if (e.tok->kind != TK_EOF) error_tok(e.tok, "extra token in #if");
    return v;
}

static CondIncl *push_cond_incl(Token *tok, int included)
{
    CondIncl *ci = xcalloc(sizeof(CondIncl));
    ci->next = cond_incl;
    ci->ctx = 0;
    ci->tok = tok;
    ci->included = included;
    cond_incl = ci;
    return ci;
}

static Macro *add_macro(char *name, int is_objlike, Token *body)
{
    Macro *m = xcalloc(sizeof(Macro));
    m->name = name;
    m->is_objlike = is_objlike;
    m->body = body;
    map_put(&macros, name, m);
    return m;
}

static MacroParam *read_macro_params(Token **rest, Token *tok, char **va_args_name)
{
    MacroParam head = {0};
    MacroParam *cur = &head;
    while (!tok_equal(tok, ")")) {
        if (cur != &head) tok = tok_skip(tok, ",");
        if (tok_equal(tok, "...")) {
            *va_args_name = "__VA_ARGS__";
            *rest = tok_skip(tok->next, ")");
            return head.next;
        }
        if (tok->kind != TK_IDENT) error_tok(tok, "expected an identifier");
        if (tok_equal(tok->next, "...")) {
            *va_args_name = xstrndup(tok->loc, tok->len);
            *rest = tok_skip(tok->next->next, ")");
            return head.next;
        }
        MacroParam *m = xcalloc(sizeof(MacroParam));
        m->name = xstrndup(tok->loc, tok->len);
        cur = cur->next = m;
        tok = tok->next;
    }
    *rest = tok->next;
    return head.next;
}

static void read_macro_definition(Token **rest, Token *tok)
{
    if (tok->kind != TK_IDENT) error_tok(tok, "macro name must be an identifier");
    char *name = xstrndup(tok->loc, tok->len);
    tok = tok->next;
    if (!tok->has_space && tok_equal(tok, "(")) {
        char *va = NULL;
        MacroParam *params = read_macro_params(&tok, tok->next, &va);
        Macro *m = add_macro(name, 0, copy_line(rest, tok));
        m->params = params;
        m->va_args_name = va;
    } else {
        add_macro(name, 1, copy_line(rest, tok));
    }
}

static MacroArg *read_macro_arg_one(Token **rest, Token *tok, int read_rest)
{
    Token head = {0};
    Token *cur = &head;
    int level = 0;
    for (;;) {
        if (level == 0 && tok_equal(tok, ")")) break;
        if (level == 0 && !read_rest && tok_equal(tok, ",")) break;
        if (tok->kind == TK_EOF) error_tok(tok, "premature end of input in macro arguments");
        if (tok_equal(tok, "(")) level++;
        else if (tok_equal(tok, ")")) level--;
        cur = cur->next = copy_token(tok);
        tok = tok->next;
    }
    cur->next = new_eof(tok);
    MacroArg *arg = xcalloc(sizeof(MacroArg));
    arg->tok = head.next;
    *rest = tok;
    return arg;
}

static MacroArg *read_macro_args(Token **rest, Token *tok, MacroParam *params, char *va_args_name)
{
    Token *start = tok;
    tok = tok->next->next;   /* skip name and ( */
    MacroArg head = {0};
    MacroArg *cur = &head;
    MacroParam *pp = params;
    for (; pp; pp = pp->next) {
        if (cur != &head) tok = tok_skip(tok, ",");
        cur = cur->next = read_macro_arg_one(&tok, tok, 0);
        cur->name = pp->name;
    }
    if (va_args_name) {
        MacroArg *arg;
        if (tok_equal(tok, ")")) {
            arg = xcalloc(sizeof(MacroArg));
            arg->tok = new_eof(tok);
        } else {
            if (pp != params) tok = tok_skip(tok, ",");
            arg = read_macro_arg_one(&tok, tok, 1);
        }
        arg->name = va_args_name;
        arg->is_va_args = 1;
        cur = cur->next = arg;
    } else if (pp) {
        error_tok(start, "too many arguments");
    }
    if (!tok_equal(tok, ")")) error_tok(start, "too many arguments to macro");
    *rest = tok;
    return head.next;
}

static MacroArg *find_arg(MacroArg *args, Token *tok)
{
    for (MacroArg *ap = args; ap; ap = ap->next)
        if (tok->len == (int)strlen(ap->name) && !strncmp(tok->loc, ap->name, tok->len)) return ap;
    return NULL;
}

/* Concatenate two tokens into one. */
static Token *paste(Token *lhs, Token *rhs)
{
    char *buf = format("%.*s%.*s", lhs->len, lhs->loc, rhs->len, rhs->loc);
    Token *tok = tokenize(new_file(lhs->file ? lhs->file->name : "<paste>", buf));
    if (tok->next->kind != TK_EOF) error_tok(lhs, "pasting forms '%s', an invalid token", buf);
    tok->file = lhs->file;
    tok->line = lhs->line;
    return tok;
}

static int has_varargs(MacroArg *args)
{
    for (MacroArg *ap = args; ap; ap = ap->next)
        if (!strcmp(ap->name, "__VA_ARGS__") || ap->is_va_args) return ap->tok->kind != TK_EOF;
    return 0;
}

/* Replace parameters in a function-like macro body. */
static Token *subst(Token *tok, MacroArg *args)
{
    Token head = {0};
    Token *cur = &head;
    while (tok->kind != TK_EOF) {
        if (tok_equal(tok, "#")) {
            MacroArg *arg = find_arg(args, tok->next);
            if (!arg) error_tok(tok->next, "'#' is not followed by a macro parameter");
            cur = cur->next = stringize(tok, arg->tok);
            tok = tok->next->next;
            continue;
        }
        /* GNU: , ## __VA_ARGS__ drops the comma if there are no varargs */
        if (tok_equal(tok, ",") && tok_equal(tok->next, "##")) {
            MacroArg *arg = find_arg(args, tok->next->next);
            if (arg && arg->is_va_args) {
                if (arg->tok->kind == TK_EOF) {
                    tok = tok->next->next->next;
                } else {
                    cur = cur->next = copy_token(tok);
                    tok = tok->next->next;
                }
                continue;
            }
        }
        if (tok_equal(tok, "##")) {
            if (cur == &head) error_tok(tok, "'##' cannot appear at start of macro expansion");
            if (tok->next->kind == TK_EOF) error_tok(tok, "'##' cannot appear at end of macro expansion");
            MacroArg *arg = find_arg(args, tok->next);
            if (arg) {
                if (arg->tok->kind != TK_EOF) {
                    *cur = *paste(cur, arg->tok);
                    for (Token *t = arg->tok->next; t->kind != TK_EOF; t = t->next)
                        cur = cur->next = copy_token(t);
                }
                tok = tok->next->next;
                continue;
            }
            *cur = *paste(cur, tok->next);
            tok = tok->next->next;
            continue;
        }
        MacroArg *arg = find_arg(args, tok);
        if (arg && tok_equal(tok->next, "##")) {
            Token *rhs = tok->next->next;
            if (arg->tok->kind == TK_EOF) {
                MacroArg *arg2 = find_arg(args, rhs);
                if (arg2) {
                    for (Token *t = arg2->tok; t->kind != TK_EOF; t = t->next)
                        cur = cur->next = copy_token(t);
                } else {
                    cur = cur->next = copy_token(rhs);
                }
                tok = rhs->next;
                continue;
            }
            for (Token *t = arg->tok; t->kind != TK_EOF; t = t->next)
                cur = cur->next = copy_token(t);
            tok = tok->next;
            continue;
        }
        if (arg) {
            Token *t = preprocess2(arg->tok);
            if (t->kind != TK_EOF) {
                t->at_bol = tok->at_bol;
                t->has_space = tok->has_space;
            }
            for (; t->kind != TK_EOF; t = t->next) cur = cur->next = copy_token(t);
            tok = tok->next;
            continue;
        }
        cur = cur->next = copy_token(tok);
        tok = tok->next;
    }
    cur->next = tok;
    (void)has_varargs;
    return head.next;
}

static int expand_macro(Token **rest, Token *tok)
{
    if (hideset_contains(tok->hideset, tok->loc, tok->len)) return 0;
    Macro *m = find_macro(tok);
    if (!m) return 0;

    if (m->handler) {
        *rest = m->handler(tok);
        (*rest)->next = tok->next;
        (*rest)->at_bol = tok->at_bol;
        (*rest)->has_space = tok->has_space;
        return 1;
    }

    if (m->is_objlike) {
        Hideset *hs = hideset_union(tok->hideset, new_hideset(m->name));
        Token *body = add_hideset(m->body, hs);
        for (Token *t = body; t->kind != TK_EOF; t = t->next) t->origin = tok;
        *rest = append(body, tok->next);
        (*rest)->at_bol = tok->at_bol;
        (*rest)->has_space = tok->has_space;
        return 1;
    }

    if (!tok_equal(tok->next, "(")) return 0;

    Token *macro_token = tok;
    MacroArg *args = read_macro_args(&tok, tok, m->params, m->va_args_name);
    Token *rparen = tok;

    Hideset *hs = hideset_intersection(macro_token->hideset, rparen->hideset);
    hs = hideset_union(hs, new_hideset(m->name));

    Token *body = subst(m->body, args);
    body = add_hideset(body, hs);
    for (Token *t = body; t->kind != TK_EOF; t = t->next) t->origin = macro_token;
    *rest = append(body, tok->next);
    (*rest)->at_bol = macro_token->at_bol;
    (*rest)->has_space = macro_token->has_space;
    return 1;
}

static char *search_include_paths(StrList *list, const char *filename)
{
    for (int i = 0; i < list->len; i++) {
        char *path = format("%s/%s", list->items[i], filename);
        if (file_exists(path)) return path;
        free(path);
    }
    return NULL;
}

static char *find_include(const char *filename, int quoted, Token *from)
{
    if (filename[0] == '/') return file_exists(filename) ? xstrdup(filename) : NULL;
    if (quoted) {
        char *dir = path_dir(from->file->name);
        char *path = format("%s/%s", dir, filename);
        if (file_exists(path)) return path;
    }
    char *p = search_include_paths(&include_paths, filename);
    if (p) return p;
    return search_include_paths(&sys_include_paths, filename);
}

static char *read_include_filename(Token **rest, Token *tok, int *quoted)
{
    if (tok->kind == TK_STR) {
        *quoted = 1;
        *rest = skip_line(tok->next);
        return xstrndup(tok->loc + 1, tok->len - 2);
    }
    if (tok_equal(tok, "<")) {
        Token *start = tok;
        for (; !tok_equal(tok, ">"); tok = tok->next)
            if (tok->at_bol || tok->kind == TK_EOF) error_tok(start, "expected '>'");
        *quoted = 0;
        *rest = skip_line(tok->next);
        char *s = join_tokens(start->next, tok);
        /* join_tokens keeps spaces; header names never contain any */
        char *d = s;
        for (char *p = s; *p; p++) if (*p != ' ') *d++ = *p;
        *d = 0;
        return s;
    }
    if (tok->kind == TK_IDENT) {
        Token *line = copy_line(rest, tok);
        Token *t = preprocess2(line);
        Token *dummy;
        return read_include_filename(&dummy, t, quoted);
    }
    error_tok(tok, "expected a filename");
    return NULL;
}

static Token *include_file(Token *tok, char *path, Token *filename_tok)
{
    if (map_get(&pragma_once, path)) return tok;
    Token *tok2 = tokenize_file(path);
    if (!tok2) error_tok(filename_tok, "%s: cannot open file", path);
    return append(tok2, tok);
}

static Token *preprocess2(Token *tok)
{
    Token head = {0};
    Token *cur = &head;

    while (tok->kind != TK_EOF) {
        if (expand_macro(&tok, tok)) continue;

        if (!is_hash(tok)) {
            cur = cur->next = tok;
            tok = tok->next;
            continue;
        }

        Token *start = tok;
        tok = tok->next;

        if (tok_equal(tok, "include") || tok_equal(tok, "include_next")) {
            int quoted;
            char *filename = read_include_filename(&tok, tok->next, &quoted);
            char *path = find_include(filename, quoted, start);
            if (!path) error_tok(start, "%s: file not found", filename);
            tok = include_file(tok, path, start->next->next);
            continue;
        }
        if (tok_equal(tok, "define")) {
            read_macro_definition(&tok, tok->next);
            continue;
        }
        if (tok_equal(tok, "undef")) {
            tok = tok->next;
            if (tok->kind != TK_IDENT) error_tok(tok, "macro name must be an identifier");
            char *name = xstrndup(tok->loc, tok->len);
            map_del(&macros, name);
            tok = skip_line(tok->next);
            continue;
        }
        if (tok_equal(tok, "if")) {
            int val = eval_const_expr(&tok, tok);
            push_cond_incl(start, val != 0);
            if (!val) tok = skip_cond_incl(tok);
            continue;
        }
        if (tok_equal(tok, "ifdef")) {
            int defined = find_macro(tok->next) != NULL;
            push_cond_incl(tok, defined);
            tok = skip_line(tok->next->next);
            if (!defined) tok = skip_cond_incl(tok);
            continue;
        }
        if (tok_equal(tok, "ifndef")) {
            int defined = find_macro(tok->next) != NULL;
            push_cond_incl(tok, !defined);
            tok = skip_line(tok->next->next);
            if (defined) tok = skip_cond_incl(tok);
            continue;
        }
        if (tok_equal(tok, "elif")) {
            if (!cond_incl || cond_incl->ctx == 2) error_tok(start, "stray #elif");
            cond_incl->ctx = 1;
            if (!cond_incl->included && eval_const_expr(&tok, tok)) {
                cond_incl->included = 1;
            } else {
                while (!tok->at_bol) tok = tok->next;
                tok = skip_cond_incl(tok);
            }
            continue;
        }
        if (tok_equal(tok, "else")) {
            if (!cond_incl || cond_incl->ctx == 2) error_tok(start, "stray #else");
            cond_incl->ctx = 2;
            tok = skip_line(tok->next);
            if (cond_incl->included) tok = skip_cond_incl(tok);
            continue;
        }
        if (tok_equal(tok, "endif")) {
            if (!cond_incl) error_tok(start, "stray #endif");
            cond_incl = cond_incl->next;
            tok = skip_line(tok->next);
            continue;
        }
        if (tok_equal(tok, "pragma")) {
            if (tok_equal(tok->next, "once")) map_put(&pragma_once, tok->file->name, (void *)1);
            do tok = tok->next; while (!tok->at_bol);
            continue;
        }
        if (tok_equal(tok, "error")) error_tok(tok, "#error %s", join_tokens(tok->next, NULL));
        if (tok_equal(tok, "warning")) {
            Token *s = tok;
            Token *line = copy_line(&tok, tok->next);
            warn_tok(s, "#warning %s", join_tokens(line, NULL));
            continue;
        }
        if (tok_equal(tok, "line") || tok->kind == TK_PPNUM) {
            do tok = tok->next; while (!tok->at_bol);
            continue;
        }
        if (tok->at_bol) continue;          /* null directive */
        if (cpp_asm_mode) {                  /* "# comment" in assembly */
            while (!tok->at_bol) tok = tok->next;
            continue;
        }
        error_tok(tok, "invalid preprocessor directive");
    }
    cur->next = tok;
    return head.next;
}

static Token *file_macro(Token *tmpl)
{
    while (tmpl->origin) tmpl = tmpl->origin;
    return new_str_token(tmpl->file->name, tmpl);
}

static Token *line_macro(Token *tmpl)
{
    while (tmpl->origin) tmpl = tmpl->origin;
    return new_num_token(tmpl->line, tmpl);
}

static void define_text(char *text)
{
    Token *tok = tokenize_string("<built-in>", text);
    preprocess2(tok);
}

void cpp_define(const char *name, const char *value)
{
    define_text(format("#define %s %s\n", name, value));
}

void cpp_undef(const char *name)
{
    map_del(&macros, name);
}

void cpp_init(void)
{
    /* a fresh preprocessor for every translation unit */
    memset(&macros, 0, sizeof macros);
    memset(&pragma_once, 0, sizeof pragma_once);
    cond_incl = NULL;
    define_text(xstrdup(
        "#define __STDC__ 1\n"
        "#define __STDC_VERSION__ 201112L\n"
        "#define __STDC_HOSTED__ 1\n"
        "#define __i386__ 1\n"
        "#define __i386 1\n"
        "#define __i686__ 1\n"
        "#define __ILP32__ 1\n"
        "#define __kitunix__ 1\n"
        "#define __KCC__ 1\n"
        "#define __CHAR_BIT__ 8\n"
        "#define __SIZEOF_SHORT__ 2\n"
        "#define __SIZEOF_INT__ 4\n"
        "#define __SIZEOF_LONG__ 4\n"
        "#define __SIZEOF_POINTER__ 4\n"
        "#define __SIZE_TYPE__ unsigned int\n"
        "#define __PTRDIFF_TYPE__ int\n"
        "#define __INT_MAX__ 2147483647\n"
        "#define __ORDER_LITTLE_ENDIAN__ 1234\n"
        "#define __BYTE_ORDER__ 1234\n"));
    Macro *m = add_macro("__FILE__", 1, NULL);
    m->handler = file_macro;
    m = add_macro("__LINE__", 1, NULL);
    m->handler = line_macro;
}

Token *preprocess(Token *tok)
{
    tok = preprocess2(tok);
    if (cond_incl) error_tok(cond_incl->tok, "unterminated conditional directive");
    return tok;
}

void print_tokens(Buf *out, Token *tok)
{
    int line = 1;
    for (; tok->kind != TK_EOF; tok = tok->next) {
        if (line > 1 && tok->at_bol) buf_putc(out, '\n');
        else if (line > 1 && tok->has_space) buf_putc(out, ' ');
        buf_write(out, tok->loc, tok->len);
        line++;
    }
    buf_putc(out, '\n');
}

/* ======================================================================
 * Converting preprocessing tokens into C tokens
 * ====================================================================== */

static int is_keyword(Token *tok)
{
    static Map kw;
    if (!kw.cap) {
        static const char *words[] = {
            "return", "if", "else", "for", "while", "int", "sizeof", "char", "struct",
            "union", "short", "long", "void", "typedef", "_Bool", "enum", "static",
            "goto", "break", "continue", "switch", "case", "default", "extern",
            "_Alignof", "_Alignas", "do", "signed", "unsigned", "const", "volatile",
            "auto", "register", "restrict", "__restrict", "__restrict__", "_Noreturn",
            "float", "double", "typeof", "__typeof", "__typeof__", "inline", "__inline",
            "__inline__", "_Thread_local", "__thread", "_Atomic", "__attribute__",
            "__attribute", "__signed__", "__signed", "__const", "__const__",
            "__volatile__", "__volatile", "asm", "__asm__", "__asm", "__extension__",
            "_Static_assert", "__builtin_offsetof", NULL
        };
        for (int i = 0; words[i]; i++) map_put(&kw, words[i], (void *)1);
    }
    return map_getn(&kw, tok->loc, tok->len) != NULL;
}

/* Value of a pp-number; reports suffixes through *is_unsigned / type. */
static int parse_int_literal(Token *tok, int *is_unsigned, int *is_long, int *base_out)
{
    char *p = tok->loc, *end = tok->loc + tok->len;
    int base = 10;
    if ((end - p) > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && is_hex(p[2])) { p += 2; base = 16; }
    else if ((end - p) > 2 && p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) { p += 2; base = 2; }
    else if (p[0] == '0') base = 8;
    unsigned v = 0;
    int overflow = 0;
    for (; p < end; p++) {
        int d;
        if (is_digit(*p)) d = *p - '0';
        else if (base == 16 && is_hex(*p)) d = from_hex(*p);
        else break;
        if (d >= base) error_tok(tok, "invalid digit in constant");
        if (v > (0xFFFFFFFFu - (unsigned)d) / (unsigned)base) overflow = 1;
        v = v * (unsigned)base + (unsigned)d;
    }
    int u = 0, l = 0;
    for (; p < end; p++) {
        if (*p == 'u' || *p == 'U') u++;
        else if (*p == 'l' || *p == 'L') l++;
        else error_tok(tok, "invalid suffix on integer constant");
    }
    if (l > 1) error_tok(tok, "long long is not supported by this compiler");
    if (u > 1) error_tok(tok, "invalid suffix on integer constant");
    if (overflow) error_tok(tok, "integer constant is too large");
    *is_unsigned = u;
    *is_long = l;
    *base_out = base;
    return (int)v;
}

static int pp_number_value(Token *tok, int *is_unsigned)
{
    int l, b;
    return parse_int_literal(tok, is_unsigned, &l, &b);
}

static void convert_number(Token *tok)
{
    for (int i = 0; i < tok->len; i++)
        if (tok->loc[i] == '.' || ((tok->loc[i] == 'e' || tok->loc[i] == 'E') &&
                                   !(tok->len > 1 && (tok->loc[1] == 'x' || tok->loc[1] == 'X'))))
            error_tok(tok, "floating point is not supported by this compiler");
    int u, l, base;
    int v = parse_int_literal(tok, &u, &l, &base);
    Type *ty;
    unsigned uv = (unsigned)v;
    if (u) ty = l ? ty_ulong : ty_uint;
    else if (uv <= 0x7fffffffu) ty = l ? ty_long : ty_int;
    else ty = base == 10 ? ty_ulong : (l ? ty_ulong : ty_uint);
    tok->kind = TK_NUM;
    tok->val = v;
    tok->ty = ty;
}

void convert_pp_tokens(Token *tok)
{
    for (Token *t = tok; t->kind != TK_EOF; t = t->next) {
        if (t->kind == TK_IDENT && is_keyword(t)) t->kind = TK_KEYWORD;
        else if (t->kind == TK_PPNUM) convert_number(t);
        else if (t->kind == TK_CHAR) t->ty = ty_int;
    }
    /* join adjacent string literals */
    for (Token *t = tok; t->kind != TK_EOF; t = t->next) {
        if (t->kind != TK_STR) continue;
        while (t->next->kind == TK_STR) {
            Token *n = t->next;
            int len = t->str_len - 1 + n->str_len;
            char *s = xmalloc(len);
            memcpy(s, t->str, t->str_len - 1);
            memcpy(s + t->str_len - 1, n->str, n->str_len);
            t->str = s;
            t->str_len = len;
            t->next = n->next;
        }
        t->ty = array_of(ty_char, t->str_len);
    }
}
