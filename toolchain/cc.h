/*
 * kcc - the Kitun-ix C toolchain.
 *
 * One program, several names (like busybox):
 *   cc   preprocess + compile C to i386 assembly, assemble, link
 *   as   assemble AT&T-syntax i386 assembly into an ELF32 object
 *   ld   link ELF32 objects and ar archives into a static executable
 *   ar   create, list and extract ar archives
 *
 * The code builds both with the host compiler (for development) and inside
 * Kitun-ix itself, so it sticks to a small, portable subset of C and libc:
 * no long long, no floating point, only 32-bit target arithmetic.
 */
#ifndef KCC_H
#define KCC_H

#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- util.c ---------------- */

void *xmalloc(int n);
void *xcalloc(int n);
void *xrealloc(void *p, int n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, int n);
char *format(const char *fmt, ...);
void fatal(const char *fmt, ...);
void warn_msg(const char *fmt, ...);
extern const char *progname;

typedef struct {
    char *data;
    int len, cap;
} Buf;

void buf_grow(Buf *b, int n);
void buf_putc(Buf *b, int c);
void buf_write(Buf *b, const void *p, int n);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);
void buf_u8(Buf *b, int v);
void buf_u16(Buf *b, int v);
void buf_u32(Buf *b, unsigned v);
void buf_zero(Buf *b, int n);
void buf_align(Buf *b, int a);
void put_u16(char *p, int v);
void put_u32(char *p, unsigned v);
unsigned get_u16(const char *p);
unsigned get_u32(const char *p);

int read_file(const char *path, char **out, int *len);   /* 0 ok, -1 error */
int write_file(const char *path, const char *data, int len);
int file_exists(const char *path);
char *path_dir(const char *path);
char *path_base(const char *path);
int ends_with(const char *s, const char *suffix);

/* A tiny string -> pointer hash map. */
typedef struct {
    char **keys;
    void **vals;
    int cap, used;
} Map;
void *map_get(Map *m, const char *key);
void *map_getn(Map *m, const char *key, int len);
void map_put(Map *m, const char *key, void *val);
void map_del(Map *m, const char *key);

typedef struct {
    char **items;
    int len, cap;
} StrList;
void strlist_push(StrList *l, char *s);

/* ---------------- cpp.c: tokenizer + preprocessor ---------------- */

typedef enum {
    TK_IDENT, TK_PUNCT, TK_KEYWORD, TK_STR, TK_NUM, TK_PPNUM, TK_CHAR, TK_EOF
} TokenKind;

typedef struct SrcFile {
    char *name;
    char *contents;
    int index;
} SrcFile;

typedef struct Hideset Hideset;
typedef struct Type Type;

typedef struct Token Token;
struct Token {
    TokenKind kind;
    Token *next;
    char *loc;
    int len;
    int val;            /* TK_NUM / TK_CHAR value */
    Type *ty;           /* TK_NUM / TK_STR / TK_CHAR type */
    char *str;          /* TK_STR decoded contents (NUL terminated) */
    int str_len;        /* including the terminating NUL */
    SrcFile *file;
    int line;
    int at_bol;
    int has_space;
    Hideset *hideset;
    Token *origin;      /* macro expansion: where it came from */
};

extern StrList include_paths;      /* -I */
extern StrList sys_include_paths;  /* compiler + libc headers */

void cpp_define(const char *name, const char *value);
void cpp_undef(const char *name);
void cpp_init(void);
Token *tokenize_file(const char *path);
Token *tokenize_string(char *name, char *text);
Token *preprocess(Token *tok);
void print_tokens(Buf *out, Token *tok);
void error_tok(Token *tok, const char *fmt, ...);
void warn_tok(Token *tok, const char *fmt, ...);
int tok_equal(Token *tok, const char *s);
Token *tok_skip(Token *tok, const char *s);
int tok_consume(Token **rest, Token *tok, const char *s);
void convert_pp_tokens(Token *tok);
extern int cpp_asm_mode;   /* preprocessing a .S file: be lenient */

/* ---------------- parse.c ---------------- */

typedef struct Obj Obj;
typedef struct Node Node;
typedef struct Member Member;
typedef struct Reloc Reloc;

struct Reloc {
    Reloc *next;
    int offset;
    char *label;
    int addend;
};

struct Obj {
    Obj *next;
    char *name;
    Type *ty;
    Token *tok;
    int is_local;
    int is_param;
    int offset;          /* locals: %ebp-relative */
    int align;

    /* globals and functions */
    int is_function;
    int is_definition;
    int is_static;
    int is_tentative;
    char *init_data;
    Reloc *rel;
    int is_rodata;

    /* functions */
    Obj *params;
    Node *body;
    Obj *locals;
    int stack_size;
    int is_inline;
    int is_referenced;
};

typedef enum {
    ND_NULL_EXPR, ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_NEG, ND_MOD,
    ND_BITAND, ND_BITOR, ND_BITXOR, ND_SHL, ND_SHR,
    ND_EQ, ND_NE, ND_LT, ND_LE,
    ND_ASSIGN, ND_COND, ND_COMMA, ND_MEMBER, ND_ADDR, ND_DEREF,
    ND_NOT, ND_BITNOT, ND_LOGAND, ND_LOGOR,
    ND_RETURN, ND_IF, ND_FOR, ND_DO, ND_SWITCH, ND_CASE, ND_BLOCK,
    ND_GOTO, ND_LABEL, ND_FUNCALL, ND_EXPR_STMT, ND_STMT_EXPR,
    ND_VAR, ND_NUM, ND_CAST, ND_MEMZERO
} NodeKind;

struct Node {
    NodeKind kind;
    Node *next;
    Type *ty;
    Token *tok;

    Node *lhs, *rhs;
    Node *cond, *then, *els, *init, *inc;
    char *brk_label, *cont_label;
    Node *body;
    Member *member;

    Type *func_ty;
    Node *args;
    Obj *ret_buffer;    /* struct-returning calls: caller-allocated result */

    char *label;            /* goto / label */
    char *unique_label;
    Node *goto_next;

    Node *case_next, *default_case;
    int case_begin, case_end;

    Obj *var;
    int val;
};

typedef enum {
    TY_VOID, TY_BOOL, TY_CHAR, TY_SHORT, TY_INT, TY_LONG, TY_ENUM,
    TY_PTR, TY_FUNC, TY_ARRAY, TY_STRUCT, TY_UNION
} TypeKind;

struct Type {
    TypeKind kind;
    int size;
    int align;
    int is_unsigned;
    Type *origin;

    Type *base;
    Token *name;
    Token *name_pos;
    int array_len;

    Member *members;
    int is_flexible;
    int is_packed;

    Type *return_ty;
    Type *params;
    int is_variadic;
    int is_prototyped;
    Type *next;
};

struct Member {
    Member *next;
    Type *ty;
    Token *tok;
    Token *name;
    int idx;
    int align;
    int offset;
};

extern Type *ty_void, *ty_bool, *ty_char, *ty_short, *ty_int, *ty_long;
extern Type *ty_uchar, *ty_ushort, *ty_uint, *ty_ulong;

int is_integer(Type *ty);
int is_scalar(Type *ty);
Type *copy_type(Type *ty);
Type *pointer_to(Type *base);
Type *func_type(Type *return_ty);
Type *array_of(Type *base, int size);
Type *enum_type(void);
Type *struct_type(void);
void add_type(Node *node);
int align_to(int n, int align);

Obj *parse(Token *tok);

/* ---------------- gen.c ---------------- */

void codegen(Obj *prog, Buf *out, const char *srcname);

/* ---------------- as.c ---------------- */

/* Assemble `src` (NUL-terminated). Returns 0 on success, object in *out. */
int assemble(const char *name, char *src, Buf *out);
int as_main(int argc, char **argv);

/* ---------------- ld.c ---------------- */

typedef struct {
    char *name;
    char *data;
    int len;
} InputFile;

typedef struct {
    InputFile *files;
    int nfiles, cap;
    char *entry;
    char *output;
    unsigned base;
} LinkJob;

void link_add(LinkJob *job, char *name, char *data, int len);
int link_run(LinkJob *job);
char *find_library(StrList *dirs, const char *name);
int ld_main(int argc, char **argv);

/* ---------------- ar.c ---------------- */

int ar_main(int argc, char **argv);

/* ---------------- main.c ---------------- */

int cc_main(int argc, char **argv);

#endif
