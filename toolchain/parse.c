/* C parser: tokens -> typed AST. Also the type system. */
#include "cc.h"

/* ======================================================================
 * Types
 * ====================================================================== */

static Type ty_void_s = { TY_VOID, 1, 1, 0 };
static Type ty_bool_s = { TY_BOOL, 1, 1, 1 };
static Type ty_char_s = { TY_CHAR, 1, 1, 0 };
static Type ty_short_s = { TY_SHORT, 2, 2, 0 };
static Type ty_int_s = { TY_INT, 4, 4, 0 };
static Type ty_long_s = { TY_LONG, 4, 4, 0 };
static Type ty_uchar_s = { TY_CHAR, 1, 1, 1 };
static Type ty_ushort_s = { TY_SHORT, 2, 2, 1 };
static Type ty_uint_s = { TY_INT, 4, 4, 1 };
static Type ty_ulong_s = { TY_LONG, 4, 4, 1 };

Type *ty_void = &ty_void_s;
Type *ty_bool = &ty_bool_s;
Type *ty_char = &ty_char_s;
Type *ty_short = &ty_short_s;
Type *ty_int = &ty_int_s;
Type *ty_long = &ty_long_s;
Type *ty_uchar = &ty_uchar_s;
Type *ty_ushort = &ty_ushort_s;
Type *ty_uint = &ty_uint_s;
Type *ty_ulong = &ty_ulong_s;

static Type *new_type(TypeKind kind, int size, int align)
{
    Type *ty = xcalloc(sizeof(Type));
    ty->kind = kind;
    ty->size = size;
    ty->align = align;
    return ty;
}

int align_to(int n, int align)
{
    return (n + align - 1) / align * align;
}

int is_integer(Type *ty)
{
    TypeKind k = ty->kind;
    return k == TY_BOOL || k == TY_CHAR || k == TY_SHORT || k == TY_INT || k == TY_LONG || k == TY_ENUM;
}

int is_scalar(Type *ty)
{
    return is_integer(ty) || ty->kind == TY_PTR;
}

Type *copy_type(Type *ty)
{
    Type *ret = xmalloc(sizeof(Type));
    *ret = *ty;
    ret->origin = ty;
    return ret;
}

Type *pointer_to(Type *base)
{
    Type *ty = new_type(TY_PTR, 4, 4);
    ty->base = base;
    ty->is_unsigned = 1;
    return ty;
}

Type *func_type(Type *return_ty)
{
    Type *ty = new_type(TY_FUNC, 1, 1);
    ty->return_ty = return_ty;
    return ty;
}

Type *array_of(Type *base, int len)
{
    Type *ty = new_type(TY_ARRAY, base->size * len, base->align);
    ty->base = base;
    ty->array_len = len;
    return ty;
}

Type *enum_type(void)
{
    Type *ty = new_type(TY_ENUM, 4, 4);
    return ty;
}

Type *struct_type(void)
{
    return new_type(TY_STRUCT, 0, 1);
}

static Type *get_common_type(Type *ty1, Type *ty2)
{
    if (ty1->base) return pointer_to(ty1->base);
    if (ty1->kind == TY_FUNC) return pointer_to(ty1);
    if (ty2->kind == TY_FUNC) return pointer_to(ty2);
    /* integer promotions; int and long are both 32-bit */
    int u1 = ty1->size == 4 && ty1->is_unsigned;
    int u2 = ty2->size == 4 && ty2->is_unsigned;
    return (u1 || u2) ? ty_uint : ty_int;
}

static Node *new_cast(Node *expr, Type *ty);

static void usual_arith_conv(Node **lhs, Node **rhs)
{
    Type *ty = get_common_type((*lhs)->ty, (*rhs)->ty);
    *lhs = new_cast(*lhs, ty);
    *rhs = new_cast(*rhs, ty);
}

static Type *promote(Type *ty)
{
    if (is_integer(ty) && ty->size < 4) return ty_int;
    return ty;
}

void add_type(Node *node)
{
    if (!node || node->ty) return;

    add_type(node->lhs);
    add_type(node->rhs);
    add_type(node->cond);
    add_type(node->then);
    add_type(node->els);
    add_type(node->init);
    add_type(node->inc);
    for (Node *n = node->body; n; n = n->next) add_type(n);
    for (Node *n = node->args; n; n = n->next) add_type(n);

    switch (node->kind) {
    case ND_NUM:
        node->ty = ty_int;
        return;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR:
        usual_arith_conv(&node->lhs, &node->rhs);
        node->ty = node->lhs->ty;
        return;
    case ND_NEG: {
        Type *ty = get_common_type(ty_int, node->lhs->ty);
        node->lhs = new_cast(node->lhs, ty);
        node->ty = ty;
        return;
    }
    case ND_ASSIGN:
        if (node->lhs->ty->kind == TY_ARRAY) error_tok(node->lhs->tok, "not an lvalue");
        if (node->lhs->ty->kind != TY_STRUCT && node->lhs->ty->kind != TY_UNION)
            node->rhs = new_cast(node->rhs, node->lhs->ty);
        node->ty = node->lhs->ty;
        return;
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        usual_arith_conv(&node->lhs, &node->rhs);
        node->ty = ty_int;
        return;
    case ND_FUNCALL:
        node->ty = node->func_ty->return_ty;
        return;
    case ND_NOT: case ND_LOGOR: case ND_LOGAND:
        node->ty = ty_int;
        return;
    case ND_BITNOT: case ND_SHL: case ND_SHR:
        node->ty = promote(node->lhs->ty);
        node->lhs = new_cast(node->lhs, node->ty);
        if (node->rhs) node->rhs = new_cast(node->rhs, promote(node->rhs->ty));
        return;
    case ND_VAR:
        node->ty = node->var->ty;
        return;
    case ND_COND:
        if (node->then->ty->kind == TY_VOID || node->els->ty->kind == TY_VOID) {
            node->ty = ty_void;
        } else if ((node->then->ty->kind == TY_STRUCT || node->then->ty->kind == TY_UNION)) {
            node->ty = node->then->ty;
        } else if (node->then->ty->kind == TY_PTR || node->then->ty->kind == TY_ARRAY) {
            node->ty = pointer_to(node->then->ty->base);
        } else if (node->els->ty->kind == TY_PTR || node->els->ty->kind == TY_ARRAY) {
            node->ty = pointer_to(node->els->ty->base);
        } else {
            usual_arith_conv(&node->then, &node->els);
            node->ty = node->then->ty;
        }
        return;
    case ND_COMMA:
        node->ty = node->rhs->ty;
        return;
    case ND_MEMBER:
        node->ty = node->member->ty;
        return;
    case ND_ADDR: {
        Type *ty = node->lhs->ty;
        if (ty->kind == TY_ARRAY) node->ty = pointer_to(ty->base);
        else node->ty = pointer_to(ty);
        return;
    }
    case ND_DEREF:
        if (!node->lhs->ty->base) error_tok(node->tok, "invalid pointer dereference");
        if (node->lhs->ty->base->kind == TY_VOID) error_tok(node->tok, "dereferencing a void pointer");
        node->ty = node->lhs->ty->base;
        return;
    case ND_STMT_EXPR:
        if (node->body) {
            Node *stmt = node->body;
            while (stmt->next) stmt = stmt->next;
            if (stmt->kind == ND_EXPR_STMT) { node->ty = stmt->lhs->ty; return; }
        }
        node->ty = ty_void;
        return;
    default:
        return;
    }
}

/* ======================================================================
 * Parser state
 * ====================================================================== */

typedef struct {
    Obj *var;
    Type *type_def;
    Type *enum_ty;
    int enum_val;
} VarScope;

typedef struct Scope Scope;
struct Scope {
    Scope *next;
    Map vars;
    Map tags;
};

typedef struct {
    int is_typedef;
    int is_static;
    int is_extern;
    int is_inline;
    int align;
} VarAttr;

typedef struct Initializer Initializer;
struct Initializer {
    Initializer *next;
    Type *ty;
    Token *tok;
    int is_flexible;
    Node *expr;
    Initializer **children;
    Member *mem;
};

typedef struct InitDesg InitDesg;
struct InitDesg {
    InitDesg *next;
    int idx;
    Member *member;
    Obj *var;
};

static Obj *locals;
static Obj *globals;
static Scope global_scope;
static Scope *scope = &global_scope;
static Obj *current_fn;
static Node *gotos;
static Node *labels;
static char *brk_label;
static char *cont_label;
static Node *current_switch;
static Map global_names;

static int is_typename(Token *tok);
static Type *declspec(Token **rest, Token *tok, VarAttr *attr);
static Type *typename_(Token **rest, Token *tok);
static Type *enum_specifier(Token **rest, Token *tok);
static Type *typeof_specifier(Token **rest, Token *tok);
static Type *type_suffix(Token **rest, Token *tok, Type *ty);
static Type *declarator(Token **rest, Token *tok, Type *ty);
static Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr);
static void array_initializer2(Token **rest, Token *tok, Initializer *init, int i);
static void struct_initializer2(Token **rest, Token *tok, Initializer *init, Member *mem);
static void initializer2(Token **rest, Token *tok, Initializer *init);
static Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty);
static Node *lvar_initializer(Token **rest, Token *tok, Obj *var);
static void gvar_initializer(Token **rest, Token *tok, Obj *var);
static Node *compound_stmt(Token **rest, Token *tok);
static Node *stmt(Token **rest, Token *tok);
static Node *expr_stmt(Token **rest, Token *tok);
static Node *expr(Token **rest, Token *tok);
static int eval(Node *node);
static int eval2(Node *node, char ***label);
static int eval_rval(Node *node, char ***label);
static int is_const_expr(Node *node);
static Node *assign(Token **rest, Token *tok);
static Node *logor(Token **rest, Token *tok);
static int const_expr(Token **rest, Token *tok);
static Node *conditional(Token **rest, Token *tok);
static Node *logand(Token **rest, Token *tok);
static Node *bitor_(Token **rest, Token *tok);
static Node *bitxor_(Token **rest, Token *tok);
static Node *bitand_(Token **rest, Token *tok);
static Node *equality(Token **rest, Token *tok);
static Node *relational(Token **rest, Token *tok);
static Node *shift(Token **rest, Token *tok);
static Node *add(Token **rest, Token *tok);
static Node *new_add(Node *lhs, Node *rhs, Token *tok);
static Node *new_sub(Node *lhs, Node *rhs, Token *tok);
static Node *mul(Token **rest, Token *tok);
static Node *cast(Token **rest, Token *tok);
static Member *get_struct_member(Type *ty, Token *tok);
static Type *struct_decl(Token **rest, Token *tok);
static Type *union_decl(Token **rest, Token *tok);
static Node *postfix(Token **rest, Token *tok);
static Node *funcall(Token **rest, Token *tok, Node *node);
static Node *unary(Token **rest, Token *tok);
static Node *primary(Token **rest, Token *tok);
static Token *parse_typedef(Token *tok, Type *basety);
static int is_function(Token *tok);
static Token *function(Token *tok, Type *basety, VarAttr *attr);
static Token *global_variable(Token *tok, Type *basety, VarAttr *attr);

static void enter_scope(void)
{
    Scope *sc = xcalloc(sizeof(Scope));
    sc->next = scope;
    scope = sc;
}

static void leave_scope(void)
{
    scope = scope->next;
}

static VarScope *find_var(Token *tok)
{
    for (Scope *sc = scope; sc; sc = sc->next) {
        VarScope *sc2 = map_getn(&sc->vars, tok->loc, tok->len);
        if (sc2) return sc2;
    }
    return NULL;
}

static Type *find_tag(Token *tok)
{
    for (Scope *sc = scope; sc; sc = sc->next) {
        Type *ty = map_getn(&sc->tags, tok->loc, tok->len);
        if (ty) return ty;
    }
    return NULL;
}

static Node *new_node(NodeKind kind, Token *tok)
{
    Node *node = xcalloc(sizeof(Node));
    node->kind = kind;
    node->tok = tok;
    return node;
}

static Node *new_binary(NodeKind kind, Node *lhs, Node *rhs, Token *tok)
{
    Node *node = new_node(kind, tok);
    node->lhs = lhs;
    node->rhs = rhs;
    return node;
}

static Node *new_unary(NodeKind kind, Node *expr, Token *tok)
{
    Node *node = new_node(kind, tok);
    node->lhs = expr;
    return node;
}

static Node *new_num(int val, Token *tok)
{
    Node *node = new_node(ND_NUM, tok);
    node->val = val;
    return node;
}

static Node *new_unsigned_num(int val, Token *tok)
{
    Node *node = new_num(val, tok);
    node->ty = ty_uint;
    return node;
}

static Node *new_var_node(Obj *var, Token *tok)
{
    Node *node = new_node(ND_VAR, tok);
    node->var = var;
    if (var->is_function) var->is_referenced = 1;
    return node;
}

static Node *new_cast(Node *expr, Type *ty)
{
    add_type(expr);
    Node *node = xcalloc(sizeof(Node));
    node->kind = ND_CAST;
    node->tok = expr->tok;
    node->lhs = expr;
    node->ty = copy_type(ty);
    return node;
}

static VarScope *push_scope(char *name)
{
    VarScope *sc = xcalloc(sizeof(VarScope));
    map_put(&scope->vars, name, sc);
    return sc;
}

static Obj *new_var(char *name, Type *ty)
{
    Obj *var = xcalloc(sizeof(Obj));
    var->name = name;
    var->ty = ty;
    var->align = ty->align;
    push_scope(name)->var = var;
    return var;
}

static Obj *new_lvar(char *name, Type *ty)
{
    Obj *var = new_var(name, ty);
    var->is_local = 1;
    var->next = locals;
    locals = var;
    return var;
}

static Obj *new_gvar(char *name, Type *ty)
{
    Obj *var = new_var(name, ty);
    var->next = globals;
    var->is_static = 1;
    var->is_definition = 1;
    globals = var;
    return var;
}

static char *new_unique_name(void)
{
    static int id = 0;
    return format(".L..%d", id++);
}

static Obj *new_anon_gvar(Type *ty)
{
    return new_gvar(new_unique_name(), ty);
}

static Obj *new_string_literal(char *p, int len, Type *ty)
{
    Obj *var = new_anon_gvar(ty);
    var->init_data = xmalloc(len);
    memcpy(var->init_data, p, len);
    var->is_rodata = 1;
    return var;
}

static char *get_ident(Token *tok)
{
    if (tok->kind != TK_IDENT) error_tok(tok, "expected an identifier");
    return xstrndup(tok->loc, tok->len);
}

static Type *find_typedef(Token *tok)
{
    if (tok->kind == TK_IDENT) {
        VarScope *sc = find_var(tok);
        if (sc) return sc->type_def;
    }
    return NULL;
}

static void push_tag_scope(Token *tok, Type *ty)
{
    map_put(&scope->tags, xstrndup(tok->loc, tok->len), ty);
}

/* Skip __attribute__((...)) and asm("label") decorations. */
static Token *skip_attributes(Token *tok)
{
    for (;;) {
        if (tok_equal(tok, "__attribute__") || tok_equal(tok, "__attribute")) {
            tok = tok_skip(tok->next, "(");
            int depth = 1;
            while (depth > 0) {
                if (tok->kind == TK_EOF) error_tok(tok, "unterminated __attribute__");
                if (tok_equal(tok, "(")) depth++;
                else if (tok_equal(tok, ")")) depth--;
                tok = tok->next;
            }
            continue;
        }
        if (tok_equal(tok, "__asm__") || tok_equal(tok, "__asm") || tok_equal(tok, "asm")) {
            tok = tok_skip(tok->next, "(");
            int depth = 1;
            while (depth > 0) {
                if (tok_equal(tok, "(")) depth++;
                else if (tok_equal(tok, ")")) depth--;
                tok = tok->next;
            }
            continue;
        }
        if (tok_equal(tok, "__extension__")) { tok = tok->next; continue; }
        return tok;
    }
}

/* ======================================================================
 * Declarations
 * ====================================================================== */

static Type *declspec(Token **rest, Token *tok, VarAttr *attr)
{
    enum {
        VOID = 1 << 0, BOOL = 1 << 2, CHAR = 1 << 4, SHORT = 1 << 6, INT = 1 << 8,
        LONG = 1 << 10, OTHER = 1 << 12, SIGNED = 1 << 13, UNSIGNED = 1 << 14
    };
    Type *ty = ty_int;
    int counter = 0;
    int is_const_dummy = 0;

    while (is_typename(tok)) {
        tok = skip_attributes(tok);
        if (!is_typename(tok)) break;

        if (tok_equal(tok, "typedef") || tok_equal(tok, "static") || tok_equal(tok, "extern") ||
            tok_equal(tok, "inline") || tok_equal(tok, "__inline") || tok_equal(tok, "__inline__") ||
            tok_equal(tok, "_Thread_local") || tok_equal(tok, "__thread")) {
            if (!attr) error_tok(tok, "storage class specifier is not allowed in this context");
            if (tok_equal(tok, "typedef")) attr->is_typedef = 1;
            else if (tok_equal(tok, "static")) attr->is_static = 1;
            else if (tok_equal(tok, "extern")) attr->is_extern = 1;
            else if (tok_equal(tok, "_Thread_local") || tok_equal(tok, "__thread"))
                error_tok(tok, "thread-local storage is not supported");
            else attr->is_inline = 1;
            if (attr->is_typedef && attr->is_static + attr->is_extern + attr->is_inline > 0)
                error_tok(tok, "typedef may not be used together with static, extern or inline");
            tok = tok->next;
            continue;
        }

        if (tok_equal(tok, "const") || tok_equal(tok, "volatile") || tok_equal(tok, "auto") ||
            tok_equal(tok, "register") || tok_equal(tok, "restrict") || tok_equal(tok, "__restrict") ||
            tok_equal(tok, "__restrict__") || tok_equal(tok, "_Noreturn") || tok_equal(tok, "__const") ||
            tok_equal(tok, "__const__") || tok_equal(tok, "__volatile__") || tok_equal(tok, "__volatile") ||
            tok_equal(tok, "_Atomic")) {
            is_const_dummy++;
            tok = tok->next;
            continue;
        }

        if (tok_equal(tok, "_Alignas")) {
            if (!attr) error_tok(tok, "_Alignas is not allowed in this context");
            tok = tok_skip(tok->next, "(");
            if (is_typename(tok)) attr->align = typename_(&tok, tok)->align;
            else attr->align = const_expr(&tok, tok);
            tok = tok_skip(tok, ")");
            continue;
        }

        Type *ty2 = find_typedef(tok);
        if (tok_equal(tok, "struct") || tok_equal(tok, "union") || tok_equal(tok, "enum") ||
            tok_equal(tok, "typeof") || tok_equal(tok, "__typeof") || tok_equal(tok, "__typeof__") || ty2) {
            if (counter) break;
            if (tok_equal(tok, "struct")) ty = struct_decl(&tok, tok->next);
            else if (tok_equal(tok, "union")) ty = union_decl(&tok, tok->next);
            else if (tok_equal(tok, "enum")) ty = enum_specifier(&tok, tok->next);
            else if (ty2) { ty = ty2; tok = tok->next; }
            else ty = typeof_specifier(&tok, tok->next);
            counter += OTHER;
            continue;
        }

        if (tok_equal(tok, "float") || tok_equal(tok, "double"))
            error_tok(tok, "floating point is not supported by this compiler");

        if (tok_equal(tok, "void")) counter += VOID;
        else if (tok_equal(tok, "_Bool")) counter += BOOL;
        else if (tok_equal(tok, "char")) counter += CHAR;
        else if (tok_equal(tok, "short")) counter += SHORT;
        else if (tok_equal(tok, "int")) counter += INT;
        else if (tok_equal(tok, "long")) counter += LONG;
        else if (tok_equal(tok, "signed") || tok_equal(tok, "__signed__") || tok_equal(tok, "__signed")) counter |= SIGNED;
        else if (tok_equal(tok, "unsigned")) counter |= UNSIGNED;
        else error_tok(tok, "internal error: unexpected type specifier");

        switch (counter) {
        case VOID: ty = ty_void; break;
        case BOOL: ty = ty_bool; break;
        case CHAR: case SIGNED + CHAR: ty = ty_char; break;
        case UNSIGNED + CHAR: ty = ty_uchar; break;
        case SHORT: case SHORT + INT: case SIGNED + SHORT: case SIGNED + SHORT + INT: ty = ty_short; break;
        case UNSIGNED + SHORT: case UNSIGNED + SHORT + INT: ty = ty_ushort; break;
        case INT: case SIGNED: case SIGNED + INT: ty = ty_int; break;
        case UNSIGNED: case UNSIGNED + INT: ty = ty_uint; break;
        case LONG: case LONG + INT: case SIGNED + LONG: case SIGNED + LONG + INT: ty = ty_long; break;
        case UNSIGNED + LONG: case UNSIGNED + LONG + INT: ty = ty_ulong; break;
        case LONG + LONG: case LONG + LONG + INT: case SIGNED + LONG + LONG:
        case SIGNED + LONG + LONG + INT: case UNSIGNED + LONG + LONG: case UNSIGNED + LONG + LONG + INT:
            error_tok(tok, "long long is not supported by this compiler");
            break;
        default:
            error_tok(tok, "invalid type");
        }
        tok = tok->next;
    }
    (void)is_const_dummy;
    *rest = skip_attributes(tok);
    return ty;
}

static Type *func_params(Token **rest, Token *tok, Type *ty)
{
    if (tok_equal(tok, "void") && tok_equal(tok->next, ")")) {
        *rest = tok->next->next;
        Type *fn = func_type(ty);
        fn->is_prototyped = 1;
        return fn;
    }
    if (tok_equal(tok, ")")) {
        *rest = tok->next;
        Type *fn = func_type(ty);
        fn->is_prototyped = 0;
        return fn;
    }
    Type head = {0};
    Type *cur = &head;
    int is_variadic = 0;
    while (!tok_equal(tok, ")")) {
        if (cur != &head) tok = tok_skip(tok, ",");
        if (tok_equal(tok, "...")) {
            is_variadic = 1;
            tok = tok->next;
            tok_skip(tok, ")");
            break;
        }
        Type *ty2 = declspec(&tok, tok, NULL);
        ty2 = declarator(&tok, tok, ty2);
        Token *name = ty2->name;
        if (ty2->kind == TY_ARRAY) {
            ty2 = pointer_to(ty2->base);
            ty2->name = name;
        } else if (ty2->kind == TY_FUNC) {
            ty2 = pointer_to(ty2);
            ty2->name = name;
        }
        cur = cur->next = copy_type(ty2);
    }
    Type *fn = func_type(ty);
    fn->params = head.next;
    fn->is_variadic = is_variadic;
    fn->is_prototyped = 1;
    *rest = tok->next;
    return fn;
}

static Type *array_dimensions(Token **rest, Token *tok, Type *ty)
{
    while (tok_equal(tok, "static") || tok_equal(tok, "restrict") || tok_equal(tok, "const"))
        tok = tok->next;
    if (tok_equal(tok, "]")) {
        ty = type_suffix(rest, tok->next, ty);
        return array_of(ty, -1);
    }
    int sz = const_expr(&tok, tok);
    if (sz < 0) error_tok(tok, "array size is negative");
    tok = tok_skip(tok, "]");
    ty = type_suffix(rest, tok, ty);
    return array_of(ty, sz);
}

static Type *type_suffix(Token **rest, Token *tok, Type *ty)
{
    if (tok_equal(tok, "(")) return func_params(rest, tok->next, ty);
    if (tok_equal(tok, "[")) return array_dimensions(rest, tok->next, ty);
    *rest = tok;
    return ty;
}

static Token *pointers(Token *tok, Type **ty)
{
    while (tok_consume(&tok, tok, "*")) {
        *ty = pointer_to(*ty);
        for (;;) {
            tok = skip_attributes(tok);
            if (tok_equal(tok, "const") || tok_equal(tok, "volatile") || tok_equal(tok, "restrict") ||
                tok_equal(tok, "__restrict") || tok_equal(tok, "__restrict__") || tok_equal(tok, "__const") ||
                tok_equal(tok, "__volatile__") || tok_equal(tok, "_Atomic"))
                tok = tok->next;
            else break;
        }
    }
    return tok;
}

static Type *declarator(Token **rest, Token *tok, Type *ty)
{
    tok = pointers(tok, &ty);
    tok = skip_attributes(tok);

    if (tok_equal(tok, "(") && !is_typename(tok->next) && !tok_equal(tok->next, ")")) {
        Token *start = tok;
        Type dummy = {0};
        declarator(&tok, start->next, &dummy);
        tok = tok_skip(tok, ")");
        ty = type_suffix(rest, tok, ty);
        return declarator(&tok, start->next, ty);
    }

    Token *name = NULL;
    Token *name_pos = tok;
    if (tok->kind == TK_IDENT) {
        name = tok;
        tok = tok->next;
    }
    ty = type_suffix(&tok, tok, ty);
    ty->name = name;
    ty->name_pos = name_pos;
    *rest = skip_attributes(tok);
    return ty;
}

static Type *abstract_declarator(Token **rest, Token *tok, Type *ty)
{
    tok = pointers(tok, &ty);
    if (tok_equal(tok, "(") && !is_typename(tok->next) && !tok_equal(tok->next, ")")) {
        Token *start = tok;
        Type dummy = {0};
        abstract_declarator(&tok, start->next, &dummy);
        tok = tok_skip(tok, ")");
        ty = type_suffix(rest, tok, ty);
        return abstract_declarator(&tok, start->next, ty);
    }
    return type_suffix(rest, tok, ty);
}

static Type *typename_(Token **rest, Token *tok)
{
    Type *ty = declspec(&tok, tok, NULL);
    return abstract_declarator(rest, tok, ty);
}

static int is_end(Token *tok)
{
    return tok_equal(tok, "}") || (tok_equal(tok, ",") && tok_equal(tok->next, "}"));
}

static int consume_end(Token **rest, Token *tok)
{
    if (tok_equal(tok, "}")) { *rest = tok->next; return 1; }
    if (tok_equal(tok, ",") && tok_equal(tok->next, "}")) { *rest = tok->next->next; return 1; }
    return 0;
}

static Type *enum_specifier(Token **rest, Token *tok)
{
    Type *ty = enum_type();
    tok = skip_attributes(tok);
    Token *tag = NULL;
    if (tok->kind == TK_IDENT) {
        tag = tok;
        tok = tok->next;
    }
    if (tag && !tok_equal(tok, "{")) {
        Type *t = find_tag(tag);
        if (!t) error_tok(tag, "unknown enum type");
        if (t->kind != TY_ENUM) error_tok(tag, "not an enum tag");
        *rest = tok;
        return t;
    }
    tok = tok_skip(tok, "{");
    int i = 0;
    int val = 0;
    while (!consume_end(rest, tok)) {
        if (i++ > 0) tok = tok_skip(tok, ",");
        char *name = get_ident(tok);
        tok = tok->next;
        if (tok_equal(tok, "=")) val = const_expr(&tok, tok->next);
        VarScope *sc = push_scope(name);
        sc->enum_ty = ty;
        sc->enum_val = val++;
    }
    *rest = skip_attributes(*rest);
    if (tag) push_tag_scope(tag, ty);
    return ty;
}

static Type *typeof_specifier(Token **rest, Token *tok)
{
    tok = tok_skip(tok, "(");
    Type *ty;
    if (is_typename(tok)) {
        ty = typename_(&tok, tok);
    } else {
        Node *node = expr(&tok, tok);
        add_type(node);
        ty = node->ty;
    }
    *rest = tok_skip(tok, ")");
    return ty;
}

static Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr)
{
    Node head = {0};
    Node *cur = &head;
    int i = 0;
    while (!tok_equal(tok, ";")) {
        if (i++ > 0) tok = tok_skip(tok, ",");
        Type *ty = declarator(&tok, tok, basety);
        if (ty->kind == TY_VOID) error_tok(tok, "variable declared void");
        if (!ty->name) error_tok(ty->name_pos, "variable name omitted");

        if (attr && attr->is_static) {
            /* static local variable */
            Obj *var = new_anon_gvar(ty);
            push_scope(get_ident(ty->name))->var = var;
            if (tok_equal(tok, "=")) gvar_initializer(&tok, tok->next, var);
            continue;
        }
        if (attr && attr->is_extern) {
            Obj *var = new_gvar(get_ident(ty->name), ty);
            var->is_definition = 0;
            var->is_static = 0;
            continue;
        }
        if (ty->kind == TY_FUNC) {
            /* local function prototype */
            char *name = get_ident(ty->name);
            VarScope *sc = find_var(ty->name);
            if (!sc || !sc->var || !sc->var->is_function) {
                Obj *fn = new_gvar(name, ty);
                fn->is_function = 1;
                fn->is_definition = 0;
                fn->is_static = 0;
            }
            continue;
        }

        Obj *var = new_lvar(get_ident(ty->name), ty);
        if (attr && attr->align) var->align = attr->align;

        if (tok_equal(tok, "=")) {
            Node *e = lvar_initializer(&tok, tok->next, var);
            cur = cur->next = new_unary(ND_EXPR_STMT, e, tok);
        }
        if (var->ty->size < 0) error_tok(ty->name, "variable has incomplete type");
        if (var->ty->kind == TY_VOID) error_tok(ty->name, "variable declared void");
    }
    Node *node = new_node(ND_BLOCK, tok);
    node->body = head.next;
    *rest = tok->next;
    return node;
}

/* ======================================================================
 * Initializers
 * ====================================================================== */

static Token *skip_excess_element(Token *tok)
{
    if (tok_equal(tok, "{")) {
        tok = skip_excess_element(tok->next);
        return tok_skip(tok, "}");
    }
    assign(&tok, tok);
    return tok;
}

static Initializer *new_initializer(Type *ty, int is_flexible)
{
    Initializer *init = xcalloc(sizeof(Initializer));
    init->ty = ty;
    if (ty->kind == TY_ARRAY) {
        if (is_flexible && ty->size < 0) {
            init->is_flexible = 1;
            return init;
        }
        init->children = xcalloc(sizeof(Initializer *) * (ty->array_len > 0 ? ty->array_len : 1));
        for (int i = 0; i < ty->array_len; i++) init->children[i] = new_initializer(ty->base, 0);
        return init;
    }
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        int len = 0;
        for (Member *mem = ty->members; mem; mem = mem->next) len++;
        init->children = xcalloc(sizeof(Initializer *) * (len ? len : 1));
        for (Member *mem = ty->members; mem; mem = mem->next) {
            if (is_flexible && ty->is_flexible && !mem->next) {
                Initializer *child = xcalloc(sizeof(Initializer));
                child->ty = mem->ty;
                child->is_flexible = 1;
                init->children[mem->idx] = child;
            } else {
                init->children[mem->idx] = new_initializer(mem->ty, 0);
            }
        }
        return init;
    }
    return init;
}

static void string_initializer(Token **rest, Token *tok, Initializer *init)
{
    if (init->is_flexible) {
        Initializer *n = new_initializer(array_of(init->ty->base, tok->ty->array_len), 0);
        *init = *n;
    }
    int len = init->ty->array_len < tok->ty->array_len ? init->ty->array_len : tok->ty->array_len;
    for (int i = 0; i < len; i++) init->children[i]->expr = new_num(tok->str[i], tok);
    *rest = tok->next;
}

static void array_designator(Token **rest, Token *tok, Type *ty, int *begin, int *end)
{
    *begin = const_expr(&tok, tok->next);
    if (*begin >= ty->array_len && ty->array_len >= 0) error_tok(tok, "array designator index exceeds array bounds");
    if (tok_equal(tok, "...")) {
        *end = const_expr(&tok, tok->next);
        if (*end >= ty->array_len) error_tok(tok, "array designator index exceeds array bounds");
        if (*end < *begin) error_tok(tok, "array designator range [%d, %d] is empty", *begin, *end);
    } else {
        *end = *begin;
    }
    *rest = tok_skip(tok, "]");
}

static Member *struct_designator(Token **rest, Token *tok, Type *ty)
{
    Token *start = tok;
    tok = tok_skip(tok, ".");
    if (tok->kind != TK_IDENT) error_tok(tok, "expected a field designator");
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if (mem->name && mem->name->len == tok->len && !strncmp(mem->name->loc, tok->loc, tok->len)) {
            *rest = tok->next;
            return mem;
        }
    }
    error_tok(start, "struct has no such member");
    return NULL;
}

static void designation(Token **rest, Token *tok, Initializer *init)
{
    if (tok_equal(tok, "[")) {
        if (init->ty->kind != TY_ARRAY) error_tok(tok, "array index in non-array initializer");
        int begin, end;
        array_designator(&tok, tok, init->ty, &begin, &end);
        Token *tok2 = tok;
        for (int i = begin; i <= end; i++) designation(&tok2, tok, init->children[i]);
        array_initializer2(rest, tok2, init, end + 1);
        return;
    }
    if (tok_equal(tok, ".") && init->ty->kind == TY_STRUCT) {
        Member *mem = struct_designator(&tok, tok, init->ty);
        designation(&tok, tok, init->children[mem->idx]);
        init->expr = NULL;
        struct_initializer2(rest, tok, init, mem->next);
        return;
    }
    if (tok_equal(tok, ".") && init->ty->kind == TY_UNION) {
        Member *mem = struct_designator(&tok, tok, init->ty);
        init->mem = mem;
        designation(rest, tok, init->children[mem->idx]);
        return;
    }
    if (tok_equal(tok, ".")) error_tok(tok, "field name not in struct or union initializer");
    if (tok_equal(tok, "=")) tok = tok->next;
    initializer2(rest, tok, init);
}

static int count_array_init_elements(Token *tok, Type *ty)
{
    int first = 1;
    Initializer *dummy = new_initializer(ty->base, 1);
    int i = 0, max = 0;
    while (!consume_end(&tok, tok)) {
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        if (tok_equal(tok, "[")) {
            i = const_expr(&tok, tok->next);
            if (tok_equal(tok, "...")) i = const_expr(&tok, tok->next);
            tok = tok_skip(tok, "]");
            designation(&tok, tok, dummy);
        } else {
            initializer2(&tok, tok, dummy);
        }
        i++;
        if (i > max) max = i;
    }
    return max;
}

static void array_initializer1(Token **rest, Token *tok, Initializer *init)
{
    tok = tok_skip(tok, "{");
    if (init->is_flexible) {
        int len = count_array_init_elements(tok, init->ty);
        Initializer *n = new_initializer(array_of(init->ty->base, len), 0);
        *init = *n;
    }
    int first = 1;
    if (init->is_flexible) {
        int len = count_array_init_elements(tok, init->ty);
        *init = *new_initializer(array_of(init->ty->base, len), 0);
    }
    for (int i = 0; !consume_end(rest, tok); i++) {
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        if (tok_equal(tok, "[")) {
            int begin, end;
            array_designator(&tok, tok, init->ty, &begin, &end);
            Token *tok2 = tok;
            for (int j = begin; j <= end; j++) designation(&tok2, tok, init->children[j]);
            tok = tok2;
            i = end;
            continue;
        }
        if (i < init->ty->array_len) initializer2(&tok, tok, init->children[i]);
        else tok = skip_excess_element(tok);
    }
}

static void array_initializer2(Token **rest, Token *tok, Initializer *init, int i)
{
    if (init->is_flexible) {
        int len = count_array_init_elements(tok, init->ty);
        *init = *new_initializer(array_of(init->ty->base, len), 0);
    }
    for (; i < init->ty->array_len && !is_end(tok); i++) {
        Token *start = tok;
        if (i > 0) tok = tok_skip(tok, ",");
        if (tok_equal(tok, "[") || tok_equal(tok, ".")) {
            *rest = start;
            return;
        }
        initializer2(&tok, tok, init->children[i]);
    }
    *rest = tok;
}

static void struct_initializer1(Token **rest, Token *tok, Initializer *init)
{
    tok = tok_skip(tok, "{");
    Member *mem = init->ty->members;
    int first = 1;
    while (!consume_end(rest, tok)) {
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        if (tok_equal(tok, ".")) {
            mem = struct_designator(&tok, tok, init->ty);
            designation(&tok, tok, init->children[mem->idx]);
            mem = mem->next;
            continue;
        }
        if (mem) {
            initializer2(&tok, tok, init->children[mem->idx]);
            mem = mem->next;
        } else {
            tok = skip_excess_element(tok);
        }
    }
}

static void struct_initializer2(Token **rest, Token *tok, Initializer *init, Member *mem)
{
    int first = 1;
    for (; mem && !is_end(tok); mem = mem->next) {
        Token *start = tok;
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        if (tok_equal(tok, "[") || tok_equal(tok, ".")) {
            *rest = start;
            return;
        }
        initializer2(&tok, tok, init->children[mem->idx]);
    }
    *rest = tok;
}

static void union_initializer(Token **rest, Token *tok, Initializer *init)
{
    if (tok_equal(tok, "{") && tok_equal(tok->next, ".")) {
        Member *mem = struct_designator(&tok, tok->next, init->ty);
        init->mem = mem;
        designation(&tok, tok, init->children[mem->idx]);
        *rest = tok_skip(tok, "}");
        return;
    }
    init->mem = init->ty->members;
    if (tok_equal(tok, "{")) {
        initializer2(&tok, tok->next, init->children[0]);
        tok_consume(&tok, tok, ",");
        *rest = tok_skip(tok, "}");
    } else {
        initializer2(rest, tok, init->children[0]);
    }
}

static void initializer2(Token **rest, Token *tok, Initializer *init)
{
    if (init->ty->kind == TY_ARRAY && tok->kind == TK_STR) {
        string_initializer(rest, tok, init);
        return;
    }
    if (init->ty->kind == TY_ARRAY) {
        if (tok_equal(tok, "{")) {
            if (tok->next->kind == TK_STR && tok_equal(tok->next->next, "}")) {
                string_initializer(&tok, tok->next, init);
                *rest = tok_skip(tok, "}");
                return;
            }
            array_initializer1(rest, tok, init);
        } else {
            array_initializer2(rest, tok, init, 0);
        }
        return;
    }
    if (init->ty->kind == TY_STRUCT) {
        if (tok_equal(tok, "{")) {
            struct_initializer1(rest, tok, init);
            return;
        }
        Node *e = assign(rest, tok);
        add_type(e);
        if (e->ty->kind == TY_STRUCT) {
            init->expr = e;
            return;
        }
        struct_initializer2(rest, tok, init, init->ty->members);
        return;
    }
    if (init->ty->kind == TY_UNION) {
        union_initializer(rest, tok, init);
        return;
    }
    if (tok_equal(tok, "{")) {
        initializer2(&tok, tok->next, init);
        tok_consume(&tok, tok, ",");
        *rest = tok_skip(tok, "}");
        return;
    }
    init->expr = assign(rest, tok);
}

static Type *copy_struct_type(Type *ty)
{
    ty = copy_type(ty);
    Member head = {0};
    Member *cur = &head;
    for (Member *mem = ty->members; mem; mem = mem->next) {
        Member *m = xmalloc(sizeof(Member));
        *m = *mem;
        cur = cur->next = m;
    }
    ty->members = head.next;
    return ty;
}

static Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty)
{
    Initializer *init = new_initializer(ty, 1);
    initializer2(rest, tok, init);
    if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && ty->is_flexible) {
        ty = copy_struct_type(ty);
        Member *mem = ty->members;
        while (mem->next) mem = mem->next;
        mem->ty = init->children[mem->idx]->ty;
        ty->size += mem->ty->size;
        *new_ty = ty;
        return init;
    }
    *new_ty = init->ty;
    return init;
}

static Node *init_desg_expr(InitDesg *desg, Token *tok)
{
    if (desg->var) return new_var_node(desg->var, tok);
    if (desg->member) {
        Node *node = new_unary(ND_MEMBER, init_desg_expr(desg->next, tok), tok);
        node->member = desg->member;
        return node;
    }
    Node *lhs = init_desg_expr(desg->next, tok);
    Node *rhs = new_num(desg->idx, tok);
    return new_unary(ND_DEREF, new_add(lhs, rhs, tok), tok);
}

static Node *create_lvar_init(Initializer *init, Type *ty, InitDesg *desg, Token *tok)
{
    if (ty->kind == TY_ARRAY) {
        Node *node = new_node(ND_NULL_EXPR, tok);
        for (int i = 0; i < ty->array_len; i++) {
            InitDesg desg2 = { desg, i, NULL, NULL };
            Node *rhs = create_lvar_init(init->children[i], ty->base, &desg2, tok);
            node = new_binary(ND_COMMA, node, rhs, tok);
        }
        return node;
    }
    if (ty->kind == TY_STRUCT && !init->expr) {
        Node *node = new_node(ND_NULL_EXPR, tok);
        for (Member *mem = ty->members; mem; mem = mem->next) {
            InitDesg desg2 = { desg, 0, mem, NULL };
            Node *rhs = create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
            node = new_binary(ND_COMMA, node, rhs, tok);
        }
        return node;
    }
    if (ty->kind == TY_UNION) {
        Member *mem = init->mem ? init->mem : ty->members;
        InitDesg desg2 = { desg, 0, mem, NULL };
        return create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
    }
    if (!init->expr) return new_node(ND_NULL_EXPR, tok);
    Node *lhs = init_desg_expr(desg, tok);
    return new_binary(ND_ASSIGN, lhs, init->expr, tok);
}

static Node *lvar_initializer(Token **rest, Token *tok, Obj *var)
{
    Initializer *init = initializer(rest, tok, var->ty, &var->ty);
    InitDesg desg = { NULL, 0, NULL, var };
    Node *lhs = new_node(ND_MEMZERO, tok);
    lhs->var = var;
    Node *rhs = create_lvar_init(init, var->ty, &desg, tok);
    return new_binary(ND_COMMA, lhs, rhs, tok);
}

static void write_buf(char *buf, int val, int sz)
{
    if (sz == 1) *buf = (char)val;
    else if (sz == 2) put_u16(buf, val);
    else if (sz == 4) put_u32(buf, (unsigned)val);
    else fatal("internal error: write_buf size %d", sz);
}

static Reloc *write_gvar_data(Reloc *cur, Initializer *init, Type *ty, char *buf, int offset)
{
    if (ty->kind == TY_ARRAY) {
        int sz = ty->base->size;
        for (int i = 0; i < ty->array_len; i++)
            cur = write_gvar_data(cur, init->children[i], ty->base, buf, offset + sz * i);
        return cur;
    }
    if (ty->kind == TY_STRUCT) {
        if (init->expr) error_tok(init->expr->tok, "initializer element is not a compile-time constant");
        for (Member *mem = ty->members; mem; mem = mem->next)
            cur = write_gvar_data(cur, init->children[mem->idx], mem->ty, buf, offset + mem->offset);
        return cur;
    }
    if (ty->kind == TY_UNION) {
        Member *mem = init->mem ? init->mem : ty->members;
        if (!mem) return cur;
        return write_gvar_data(cur, init->children[mem->idx], mem->ty, buf, offset);
    }
    if (!init->expr) return cur;

    char **label = NULL;
    int val = eval2(init->expr, &label);
    if (!label) {
        write_buf(buf + offset, val, ty->size);
        return cur;
    }
    if (ty->size != 4) error_tok(init->expr->tok, "address constant in a field narrower than a pointer");
    Reloc *rel = xcalloc(sizeof(Reloc));
    rel->offset = offset;
    rel->label = *label;
    rel->addend = val;
    cur->next = rel;
    return cur->next;
}

static void gvar_initializer(Token **rest, Token *tok, Obj *var)
{
    Initializer *init = initializer(rest, tok, var->ty, &var->ty);
    Reloc head = {0};
    char *buf = xcalloc(var->ty->size);
    write_gvar_data(&head, init, var->ty, buf, 0);
    var->init_data = buf;
    var->rel = head.next;
}

/* ======================================================================
 * Statements
 * ====================================================================== */

static int is_typename(Token *tok)
{
    static Map map;
    if (!map.cap) {
        static const char *kw[] = {
            "void", "_Bool", "char", "short", "int", "long", "struct", "union",
            "typedef", "enum", "static", "extern", "_Alignas", "signed", "unsigned",
            "const", "volatile", "auto", "register", "restrict", "__restrict",
            "__restrict__", "_Noreturn", "float", "double", "typeof", "__typeof",
            "__typeof__", "inline", "__inline", "__inline__", "_Thread_local", "__thread",
            "_Atomic", "__attribute__", "__attribute", "__signed__", "__signed", "__const",
            "__const__", "__volatile__", "__volatile", "__extension__", NULL
        };
        for (int i = 0; kw[i]; i++) map_put(&map, kw[i], (void *)1);
    }
    return map_getn(&map, tok->loc, tok->len) || find_typedef(tok);
}

static Node *asm_stmt(Token **rest, Token *tok)
{
    error_tok(tok, "inline assembly is not supported; put it in a .S file");
    (void)rest;
    return NULL;
}

static Node *stmt(Token **rest, Token *tok)
{
    if (tok_equal(tok, "return")) {
        Node *node = new_node(ND_RETURN, tok);
        if (tok_consume(rest, tok->next, ";")) return node;
        Node *exp = expr(&tok, tok->next);
        *rest = tok_skip(tok, ";");
        add_type(exp);
        Type *ty = current_fn->ty->return_ty;
        if (ty->kind != TY_STRUCT && ty->kind != TY_UNION) exp = new_cast(exp, ty);
        node->lhs = exp;
        return node;
    }

    if (tok_equal(tok, "if")) {
        Node *node = new_node(ND_IF, tok);
        tok = tok_skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = tok_skip(tok, ")");
        node->then = stmt(&tok, tok);
        if (tok_equal(tok, "else")) node->els = stmt(&tok, tok->next);
        *rest = tok;
        return node;
    }

    if (tok_equal(tok, "switch")) {
        Node *node = new_node(ND_SWITCH, tok);
        tok = tok_skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = tok_skip(tok, ")");
        Node *sw = current_switch;
        current_switch = node;
        char *brk = brk_label;
        brk_label = node->brk_label = new_unique_name();
        node->then = stmt(rest, tok);
        current_switch = sw;
        brk_label = brk;
        return node;
    }

    if (tok_equal(tok, "case")) {
        if (!current_switch) error_tok(tok, "stray case");
        Node *node = new_node(ND_CASE, tok);
        int begin = const_expr(&tok, tok->next);
        int end;
        if (tok_equal(tok, "...")) {
            end = const_expr(&tok, tok->next);
            if (end < begin) error_tok(tok, "empty case range specified");
        } else {
            end = begin;
        }
        tok = tok_skip(tok, ":");
        node->label = new_unique_name();
        node->lhs = stmt(rest, tok);
        node->case_begin = begin;
        node->case_end = end;
        node->case_next = current_switch->case_next;
        current_switch->case_next = node;
        return node;
    }

    if (tok_equal(tok, "default")) {
        if (!current_switch) error_tok(tok, "stray default");
        Node *node = new_node(ND_CASE, tok);
        tok = tok_skip(tok->next, ":");
        node->label = new_unique_name();
        node->lhs = stmt(rest, tok);
        current_switch->default_case = node;
        return node;
    }

    if (tok_equal(tok, "for")) {
        Node *node = new_node(ND_FOR, tok);
        tok = tok_skip(tok->next, "(");
        enter_scope();
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        if (is_typename(tok)) {
            VarAttr attr = {0};
            Type *basety = declspec(&tok, tok, &attr);
            node->init = declaration(&tok, tok, basety, &attr);
        } else {
            node->init = expr_stmt(&tok, tok);
        }
        if (!tok_equal(tok, ";")) node->cond = expr(&tok, tok);
        tok = tok_skip(tok, ";");
        if (!tok_equal(tok, ")")) node->inc = expr(&tok, tok);
        tok = tok_skip(tok, ")");
        node->then = stmt(rest, tok);
        leave_scope();
        brk_label = brk;
        cont_label = cont;
        return node;
    }

    if (tok_equal(tok, "while")) {
        Node *node = new_node(ND_FOR, tok);
        tok = tok_skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = tok_skip(tok, ")");
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(rest, tok);
        brk_label = brk;
        cont_label = cont;
        return node;
    }

    if (tok_equal(tok, "do")) {
        Node *node = new_node(ND_DO, tok);
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(&tok, tok->next);
        brk_label = brk;
        cont_label = cont;
        tok = tok_skip(tok, "while");
        tok = tok_skip(tok, "(");
        node->cond = expr(&tok, tok);
        tok = tok_skip(tok, ")");
        *rest = tok_skip(tok, ";");
        return node;
    }

    if (tok_equal(tok, "asm") || tok_equal(tok, "__asm__") || tok_equal(tok, "__asm"))
        return asm_stmt(rest, tok);

    if (tok_equal(tok, "goto")) {
        Node *node = new_node(ND_GOTO, tok);
        if (tok->next->kind != TK_IDENT) error_tok(tok->next, "computed goto is not supported");
        node->label = get_ident(tok->next);
        node->goto_next = gotos;
        gotos = node;
        *rest = tok_skip(tok->next->next, ";");
        return node;
    }

    if (tok_equal(tok, "break")) {
        if (!brk_label) error_tok(tok, "stray break");
        Node *node = new_node(ND_GOTO, tok);
        node->unique_label = brk_label;
        *rest = tok_skip(tok->next, ";");
        return node;
    }

    if (tok_equal(tok, "continue")) {
        if (!cont_label) error_tok(tok, "stray continue");
        Node *node = new_node(ND_GOTO, tok);
        node->unique_label = cont_label;
        *rest = tok_skip(tok->next, ";");
        return node;
    }

    if (tok->kind == TK_IDENT && tok_equal(tok->next, ":")) {
        Node *node = new_node(ND_LABEL, tok);
        node->label = xstrndup(tok->loc, tok->len);
        node->unique_label = new_unique_name();
        tok = skip_attributes(tok->next->next);
        if (tok_equal(tok, "}")) {
            node->lhs = new_node(ND_BLOCK, tok);
            *rest = tok;
        } else {
            node->lhs = stmt(rest, tok);
        }
        node->goto_next = labels;
        labels = node;
        return node;
    }

    if (tok_equal(tok, "{")) return compound_stmt(rest, tok->next);

    return expr_stmt(rest, tok);
}

static Node *compound_stmt(Token **rest, Token *tok)
{
    Node *node = new_node(ND_BLOCK, tok);
    Node head = {0};
    Node *cur = &head;
    enter_scope();
    while (!tok_equal(tok, "}")) {
        if (tok->kind == TK_EOF) error_tok(tok, "expected '}'");
        if (tok_equal(tok, "_Static_assert")) {
            tok = tok_skip(tok->next, "(");
            int v = const_expr(&tok, tok);
            if (tok_equal(tok, ",")) tok = tok->next->next;
            tok = tok_skip(tok_skip(tok, ")"), ";");
            if (!v) error_tok(tok, "static assertion failed");
            continue;
        }
        if (is_typename(tok) && !tok_equal(tok->next, ":")) {
            VarAttr attr = {0};
            Type *basety = declspec(&tok, tok, &attr);
            if (attr.is_typedef) {
                tok = parse_typedef(tok, basety);
                continue;
            }
            if (is_function(tok)) {
                tok = function(tok, basety, &attr);
                continue;
            }
            cur = cur->next = declaration(&tok, tok, basety, &attr);
        } else {
            cur = cur->next = stmt(&tok, tok);
        }
        add_type(cur);
    }
    leave_scope();
    node->body = head.next;
    *rest = tok->next;
    return node;
}

static Node *expr_stmt(Token **rest, Token *tok)
{
    if (tok_equal(tok, ";")) {
        *rest = tok->next;
        return new_node(ND_BLOCK, tok);
    }
    Node *node = new_node(ND_EXPR_STMT, tok);
    node->lhs = expr(&tok, tok);
    *rest = tok_skip(tok, ";");
    return node;
}

/* ======================================================================
 * Expressions
 * ====================================================================== */

static Node *expr(Token **rest, Token *tok)
{
    Node *node = assign(&tok, tok);
    if (tok_equal(tok, ",")) return new_binary(ND_COMMA, node, expr(rest, tok->next), tok);
    *rest = tok;
    return node;
}

static int eval(Node *node)
{
    return eval2(node, NULL);
}

/* Evaluate a constant expression. With `label`, also allows an address
 * constant: the result is then *label + return value. */
static int eval2(Node *node, char ***label)
{
    add_type(node);
    switch (node->kind) {
    case ND_ADD: return (int)((unsigned)eval2(node->lhs, label) + (unsigned)eval(node->rhs));
    case ND_SUB: return (int)((unsigned)eval2(node->lhs, label) - (unsigned)eval(node->rhs));
    case ND_MUL: return (int)((unsigned)eval(node->lhs) * (unsigned)eval(node->rhs));
    case ND_DIV: {
        int r = eval(node->rhs);
        if (!r) error_tok(node->tok, "division by zero in constant expression");
        if (node->ty->is_unsigned) return (int)((unsigned)eval(node->lhs) / (unsigned)r);
        return eval(node->lhs) / r;
    }
    case ND_NEG: return (int)(0u - (unsigned)eval(node->lhs));
    case ND_MOD: {
        int r = eval(node->rhs);
        if (!r) error_tok(node->tok, "division by zero in constant expression");
        if (node->ty->is_unsigned) return (int)((unsigned)eval(node->lhs) % (unsigned)r);
        return eval(node->lhs) % r;
    }
    case ND_BITAND: return eval(node->lhs) & eval(node->rhs);
    case ND_BITOR: return eval(node->lhs) | eval(node->rhs);
    case ND_BITXOR: return eval(node->lhs) ^ eval(node->rhs);
    case ND_SHL: return (int)((unsigned)eval(node->lhs) << (eval(node->rhs) & 31));
    case ND_SHR:
        if (node->ty->is_unsigned) return (int)((unsigned)eval(node->lhs) >> (eval(node->rhs) & 31));
        return eval(node->lhs) >> (eval(node->rhs) & 31);
    case ND_EQ: return eval(node->lhs) == eval(node->rhs);
    case ND_NE: return eval(node->lhs) != eval(node->rhs);
    case ND_LT:
        if (node->lhs->ty->is_unsigned) return (unsigned)eval(node->lhs) < (unsigned)eval(node->rhs);
        return eval(node->lhs) < eval(node->rhs);
    case ND_LE:
        if (node->lhs->ty->is_unsigned) return (unsigned)eval(node->lhs) <= (unsigned)eval(node->rhs);
        return eval(node->lhs) <= eval(node->rhs);
    case ND_COND: return eval(node->cond) ? eval2(node->then, label) : eval2(node->els, label);
    case ND_COMMA: return eval2(node->rhs, label);
    case ND_NOT: return !eval(node->lhs);
    case ND_BITNOT: return ~eval(node->lhs);
    case ND_LOGAND: return eval(node->lhs) && eval(node->rhs);
    case ND_LOGOR: return eval(node->lhs) || eval(node->rhs);
    case ND_CAST: {
        int val = eval2(node->lhs, label);
        if (is_integer(node->ty)) {
            switch (node->ty->size) {
            case 1:
                if (node->ty->kind == TY_BOOL) return val != 0;
                return node->ty->is_unsigned ? (int)(unsigned char)val : (int)(signed char)val;
            case 2: return node->ty->is_unsigned ? (int)(unsigned short)val : (int)(short)val;
            }
        }
        return val;
    }
    case ND_ADDR: return eval_rval(node->lhs, label);
    case ND_MEMBER:
        if (!label) error_tok(node->tok, "not a compile-time constant");
        if (node->ty->kind != TY_ARRAY) error_tok(node->tok, "invalid initializer");
        return eval_rval(node->lhs, label) + node->member->offset;
    case ND_VAR:
        if (!label) error_tok(node->tok, "not a compile-time constant");
        if (node->var->ty->kind != TY_ARRAY && node->var->ty->kind != TY_FUNC)
            error_tok(node->tok, "invalid initializer");
        if (node->var->is_local) error_tok(node->tok, "not a compile-time constant");
        *label = &node->var->name;
        return 0;
    case ND_NUM: return node->val;
    default: break;
    }
    error_tok(node->tok, "not a compile-time constant");
    return 0;
}

static int eval_rval(Node *node, char ***label)
{
    switch (node->kind) {
    case ND_VAR:
        if (node->var->is_local) error_tok(node->tok, "not a compile-time constant");
        if (!label) error_tok(node->tok, "not a compile-time constant");
        *label = &node->var->name;
        return 0;
    case ND_DEREF: return eval2(node->lhs, label);
    case ND_MEMBER: return eval_rval(node->lhs, label) + node->member->offset;
    default: break;
    }
    error_tok(node->tok, "invalid initializer");
    return 0;
}

static int is_const_expr(Node *node)
{
    add_type(node);
    switch (node->kind) {
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_BITAND: case ND_BITOR:
    case ND_BITXOR: case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
    case ND_LOGAND: case ND_LOGOR: case ND_MOD:
        return is_const_expr(node->lhs) && is_const_expr(node->rhs);
    case ND_COND:
        if (!is_const_expr(node->cond)) return 0;
        return is_const_expr(eval(node->cond) ? node->then : node->els);
    case ND_COMMA: return is_const_expr(node->rhs);
    case ND_NEG: case ND_NOT: case ND_BITNOT: case ND_CAST: return is_const_expr(node->lhs);
    case ND_NUM: return 1;
    default: return 0;
    }
}

static int const_expr(Token **rest, Token *tok)
{
    Node *node = conditional(rest, tok);
    return eval(node);
}

/* a op= b  ==>  tmp = &a, *tmp = *tmp op b */
static Node *to_assign(Node *binary)
{
    add_type(binary->lhs);
    add_type(binary->rhs);
    Token *tok = binary->tok;
    Obj *var = new_lvar("", pointer_to(binary->lhs->ty));
    Node *expr1 = new_binary(ND_ASSIGN, new_var_node(var, tok), new_unary(ND_ADDR, binary->lhs, tok), tok);
    Node *expr2 = new_binary(ND_ASSIGN,
                             new_unary(ND_DEREF, new_var_node(var, tok), tok),
                             new_binary(binary->kind,
                                        new_unary(ND_DEREF, new_var_node(var, tok), tok),
                                        binary->rhs, tok),
                             tok);
    return new_binary(ND_COMMA, expr1, expr2, tok);
}

static Node *assign(Token **rest, Token *tok)
{
    Node *node = conditional(&tok, tok);
    if (tok_equal(tok, "=")) return new_binary(ND_ASSIGN, node, assign(rest, tok->next), tok);
    if (tok_equal(tok, "+=")) return to_assign(new_add(node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "-=")) return to_assign(new_sub(node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "*=")) return to_assign(new_binary(ND_MUL, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "/=")) return to_assign(new_binary(ND_DIV, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "%=")) return to_assign(new_binary(ND_MOD, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "&=")) return to_assign(new_binary(ND_BITAND, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "|=")) return to_assign(new_binary(ND_BITOR, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "^=")) return to_assign(new_binary(ND_BITXOR, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, "<<=")) return to_assign(new_binary(ND_SHL, node, assign(rest, tok->next), tok));
    if (tok_equal(tok, ">>=")) return to_assign(new_binary(ND_SHR, node, assign(rest, tok->next), tok));
    *rest = tok;
    return node;
}

static Node *conditional(Token **rest, Token *tok)
{
    Node *cond = logor(&tok, tok);
    if (!tok_equal(tok, "?")) {
        *rest = tok;
        return cond;
    }
    if (tok_equal(tok->next, ":")) {
        /* GNU a ?: b */
        add_type(cond);
        Obj *var = new_lvar("", cond->ty);
        Node *lhs = new_binary(ND_ASSIGN, new_var_node(var, tok), cond, tok);
        Node *rhs = new_node(ND_COND, tok);
        rhs->cond = new_var_node(var, tok);
        rhs->then = new_var_node(var, tok);
        rhs->els = conditional(rest, tok->next->next);
        return new_binary(ND_COMMA, lhs, rhs, tok);
    }
    Node *node = new_node(ND_COND, tok);
    node->cond = cond;
    node->then = expr(&tok, tok->next);
    tok = tok_skip(tok, ":");
    node->els = conditional(rest, tok);
    return node;
}

static Node *logor(Token **rest, Token *tok)
{
    Node *node = logand(&tok, tok);
    while (tok_equal(tok, "||")) {
        Token *start = tok;
        node = new_binary(ND_LOGOR, node, logand(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *logand(Token **rest, Token *tok)
{
    Node *node = bitor_(&tok, tok);
    while (tok_equal(tok, "&&")) {
        Token *start = tok;
        node = new_binary(ND_LOGAND, node, bitor_(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitor_(Token **rest, Token *tok)
{
    Node *node = bitxor_(&tok, tok);
    while (tok_equal(tok, "|")) {
        Token *start = tok;
        node = new_binary(ND_BITOR, node, bitxor_(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitxor_(Token **rest, Token *tok)
{
    Node *node = bitand_(&tok, tok);
    while (tok_equal(tok, "^")) {
        Token *start = tok;
        node = new_binary(ND_BITXOR, node, bitand_(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitand_(Token **rest, Token *tok)
{
    Node *node = equality(&tok, tok);
    while (tok_equal(tok, "&")) {
        Token *start = tok;
        node = new_binary(ND_BITAND, node, equality(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *equality(Token **rest, Token *tok)
{
    Node *node = relational(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (tok_equal(tok, "==")) { node = new_binary(ND_EQ, node, relational(&tok, tok->next), start); continue; }
        if (tok_equal(tok, "!=")) { node = new_binary(ND_NE, node, relational(&tok, tok->next), start); continue; }
        *rest = tok;
        return node;
    }
}

static Node *relational(Token **rest, Token *tok)
{
    Node *node = shift(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (tok_equal(tok, "<")) { node = new_binary(ND_LT, node, shift(&tok, tok->next), start); continue; }
        if (tok_equal(tok, "<=")) { node = new_binary(ND_LE, node, shift(&tok, tok->next), start); continue; }
        if (tok_equal(tok, ">")) { node = new_binary(ND_LT, shift(&tok, tok->next), node, start); continue; }
        if (tok_equal(tok, ">=")) { node = new_binary(ND_LE, shift(&tok, tok->next), node, start); continue; }
        *rest = tok;
        return node;
    }
}

static Node *shift(Token **rest, Token *tok)
{
    Node *node = add(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (tok_equal(tok, "<<")) { node = new_binary(ND_SHL, node, add(&tok, tok->next), start); continue; }
        if (tok_equal(tok, ">>")) { node = new_binary(ND_SHR, node, add(&tok, tok->next), start); continue; }
        *rest = tok;
        return node;
    }
}

static int elem_size(Type *ty, Token *tok)
{
    Type *b = ty->base;
    if (b->kind == TY_VOID || b->kind == TY_FUNC) return 1;   /* GNU */
    if (b->size < 0) error_tok(tok, "arithmetic on a pointer to an incomplete type");
    return b->size;
}

static Node *new_add(Node *lhs, Node *rhs, Token *tok)
{
    add_type(lhs);
    add_type(rhs);
    if (is_integer(lhs->ty) && is_integer(rhs->ty)) return new_binary(ND_ADD, lhs, rhs, tok);
    if (lhs->ty->base && rhs->ty->base) error_tok(tok, "invalid operands");
    if (!lhs->ty->base && rhs->ty->base) {
        Node *tmp = lhs;
        lhs = rhs;
        rhs = tmp;
    }
    if (!lhs->ty->base || !is_integer(rhs->ty)) error_tok(tok, "invalid operands");
    rhs = new_binary(ND_MUL, new_cast(rhs, ty_int), new_num(elem_size(lhs->ty, tok), tok), tok);
    Node *n = new_binary(ND_ADD, lhs, rhs, tok);
    n->ty = lhs->ty->kind == TY_ARRAY ? pointer_to(lhs->ty->base) : lhs->ty;
    add_type(n->rhs);
    return n;
}

static Node *new_sub(Node *lhs, Node *rhs, Token *tok)
{
    add_type(lhs);
    add_type(rhs);
    if (is_integer(lhs->ty) && is_integer(rhs->ty)) return new_binary(ND_SUB, lhs, rhs, tok);
    if (lhs->ty->base && is_integer(rhs->ty)) {
        rhs = new_binary(ND_MUL, new_cast(rhs, ty_int), new_num(elem_size(lhs->ty, tok), tok), tok);
        add_type(rhs);
        Node *node = new_binary(ND_SUB, lhs, rhs, tok);
        node->ty = lhs->ty->kind == TY_ARRAY ? pointer_to(lhs->ty->base) : lhs->ty;
        return node;
    }
    if (lhs->ty->base && rhs->ty->base) {
        int sz = elem_size(lhs->ty, tok);
        Node *node = new_binary(ND_SUB, new_cast(lhs, ty_int), new_cast(rhs, ty_int), tok);
        node->ty = ty_int;
        return new_binary(ND_DIV, node, new_num(sz, tok), tok);
    }
    error_tok(tok, "invalid operands");
    return NULL;
}

static Node *add(Token **rest, Token *tok)
{
    Node *node = mul(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (tok_equal(tok, "+")) { node = new_add(node, mul(&tok, tok->next), start); continue; }
        if (tok_equal(tok, "-")) { node = new_sub(node, mul(&tok, tok->next), start); continue; }
        *rest = tok;
        return node;
    }
}

static Node *mul(Token **rest, Token *tok)
{
    Node *node = cast(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (tok_equal(tok, "*")) { node = new_binary(ND_MUL, node, cast(&tok, tok->next), start); continue; }
        if (tok_equal(tok, "/")) { node = new_binary(ND_DIV, node, cast(&tok, tok->next), start); continue; }
        if (tok_equal(tok, "%")) { node = new_binary(ND_MOD, node, cast(&tok, tok->next), start); continue; }
        *rest = tok;
        return node;
    }
}

static Node *cast(Token **rest, Token *tok)
{
    if (tok_equal(tok, "(") && is_typename(tok->next)) {
        Token *start = tok;
        Type *ty = typename_(&tok, tok->next);
        tok = tok_skip(tok, ")");
        if (tok_equal(tok, "{")) return unary(rest, start);   /* compound literal */
        Node *node = new_cast(cast(rest, tok), ty);
        node->tok = start;
        return node;
    }
    return unary(rest, tok);
}

static Node *unary(Token **rest, Token *tok)
{
    if (tok_equal(tok, "+")) return cast(rest, tok->next);
    if (tok_equal(tok, "-")) return new_unary(ND_NEG, cast(rest, tok->next), tok);
    if (tok_equal(tok, "&")) {
        Node *lhs = cast(rest, tok->next);
        add_type(lhs);
        return new_unary(ND_ADDR, lhs, tok);
    }
    if (tok_equal(tok, "*")) {
        Node *node = cast(rest, tok->next);
        add_type(node);
        if (node->ty->kind == TY_FUNC) return node;
        return new_unary(ND_DEREF, node, tok);
    }
    if (tok_equal(tok, "!")) return new_unary(ND_NOT, cast(rest, tok->next), tok);
    if (tok_equal(tok, "~")) return new_unary(ND_BITNOT, cast(rest, tok->next), tok);
    if (tok_equal(tok, "++")) return to_assign(new_add(unary(rest, tok->next), new_num(1, tok), tok));
    if (tok_equal(tok, "--")) return to_assign(new_sub(unary(rest, tok->next), new_num(1, tok), tok));
    if (tok_equal(tok, "__extension__")) return cast(rest, tok->next);
    return postfix(rest, tok);
}

static void struct_members(Token **rest, Token *tok, Type *ty)
{
    Member head = {0};
    Member *cur = &head;
    int idx = 0;
    while (!tok_equal(tok, "}")) {
        VarAttr attr = {0};
        Type *basety = declspec(&tok, tok, &attr);
        int first = 1;

        /* anonymous struct/union member */
        if ((basety->kind == TY_STRUCT || basety->kind == TY_UNION) && tok_consume(&tok, tok, ";")) {
            Member *mem = xcalloc(sizeof(Member));
            mem->ty = basety;
            mem->idx = idx++;
            mem->align = attr.align ? attr.align : mem->ty->align;
            cur = cur->next = mem;
            continue;
        }
        while (!tok_consume(&tok, tok, ";")) {
            if (!first) tok = tok_skip(tok, ",");
            first = 0;
            Member *mem = xcalloc(sizeof(Member));
            mem->ty = declarator(&tok, tok, basety);
            mem->name = mem->ty->name;
            mem->idx = idx++;
            mem->align = attr.align ? attr.align : mem->ty->align;
            if (tok_consume(&tok, tok, ":")) error_tok(tok, "bit-fields are not supported by this compiler");
            cur = cur->next = mem;
        }
    }
    if (cur != &head && cur->ty->kind == TY_ARRAY && cur->ty->array_len < 0) {
        cur->ty = array_of(cur->ty->base, 0);
        ty->is_flexible = 1;
    }
    *rest = tok->next;
    ty->members = head.next;
}

static Type *struct_union_decl(Token **rest, Token *tok)
{
    Type *ty = struct_type();
    tok = skip_attributes(tok);
    Token *tag = NULL;
    if (tok->kind == TK_IDENT) {
        tag = tok;
        tok = tok->next;
    }
    if (tag && !tok_equal(tok, "{")) {
        *rest = tok;
        Type *ty2 = find_tag(tag);
        if (ty2) return ty2;
        ty->size = -1;
        push_tag_scope(tag, ty);
        return ty;
    }
    tok = tok_skip(tok, "{");
    struct_members(&tok, tok, ty);
    /* GNU __attribute__((packed)) after the closing brace */
    for (Token *t = tok; tok_equal(t, "__attribute__") || tok_equal(t, "__attribute");) {
        Token *u = t->next;
        int depth = 0;
        do {
            if (tok_equal(u, "(")) depth++;
            else if (tok_equal(u, ")")) depth--;
            else if (tok_equal(u, "packed") || tok_equal(u, "__packed__")) ty->is_packed = 1;
            u = u->next;
        } while (depth > 0);
        t = u;
    }
    *rest = skip_attributes(tok);
    if (tag) {
        Type *ty2 = map_getn(&scope->tags, tag->loc, tag->len);
        if (ty2) {
            *ty2 = *ty;
            return ty2;
        }
        push_tag_scope(tag, ty);
    }
    return ty;
}

static Type *struct_decl(Token **rest, Token *tok)
{
    Type *ty = struct_union_decl(rest, tok);
    ty->kind = TY_STRUCT;
    if (ty->size < 0) return ty;
    int offset = 0;
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if (mem->ty->size < 0) error_tok(mem->name ? mem->name : tok, "member has incomplete type");
        int a = ty->is_packed ? 1 : mem->align;
        offset = align_to(offset, a);
        mem->offset = offset;
        offset += mem->ty->size;
        if (ty->align < a) ty->align = a;
    }
    ty->size = align_to(offset, ty->align);
    return ty;
}

static Type *union_decl(Token **rest, Token *tok)
{
    Type *ty = struct_union_decl(rest, tok);
    ty->kind = TY_UNION;
    if (ty->size < 0) return ty;
    for (Member *mem = ty->members; mem; mem = mem->next) {
        int a = ty->is_packed ? 1 : mem->align;
        if (ty->align < a) ty->align = a;
        if (ty->size < mem->ty->size) ty->size = mem->ty->size;
    }
    ty->size = align_to(ty->size, ty->align);
    return ty;
}

static Member *get_struct_member(Type *ty, Token *tok)
{
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if (!mem->name && (mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION)) {
            if (get_struct_member(mem->ty, tok)) return mem;
            continue;
        }
        if (mem->name && mem->name->len == tok->len && !strncmp(mem->name->loc, tok->loc, tok->len)) return mem;
    }
    return NULL;
}

static Node *struct_ref(Node *node, Token *tok)
{
    add_type(node);
    if (node->ty->kind != TY_STRUCT && node->ty->kind != TY_UNION)
        error_tok(node->tok, "not a struct nor a union");
    if (node->ty->size < 0) error_tok(node->tok, "dereferencing an incomplete struct");
    Type *ty = node->ty;
    for (;;) {
        Member *mem = get_struct_member(ty, tok);
        if (!mem) error_tok(tok, "no such member '%.*s'", tok->len, tok->loc);
        node = new_unary(ND_MEMBER, node, tok);
        node->member = mem;
        if (mem->name) break;
        ty = mem->ty;
    }
    return node;
}

/* x++  ==>  (typeof x)((x += 1) - 1) */
static Node *new_inc_dec(Node *node, Token *tok, int addend)
{
    add_type(node);
    return new_cast(new_add(to_assign(new_add(node, new_num(addend, tok), tok)),
                            new_num(-addend, tok), tok),
                    node->ty);
}

static Node *postfix(Token **rest, Token *tok)
{
    if (tok_equal(tok, "(") && is_typename(tok->next)) {
        /* compound literal */
        Token *start = tok;
        Type *ty = typename_(&tok, tok->next);
        tok = tok_skip(tok, ")");
        if (scope->next == NULL) {
            Obj *var = new_anon_gvar(ty);
            gvar_initializer(rest, tok, var);
            return new_var_node(var, start);
        }
        Obj *var = new_lvar("", ty);
        Node *lhs = lvar_initializer(rest, tok, var);
        Node *rhs = new_var_node(var, tok);
        return new_binary(ND_COMMA, lhs, rhs, start);
    }

    Node *node = primary(&tok, tok);
    for (;;) {
        if (tok_equal(tok, "(")) {
            node = funcall(&tok, tok->next, node);
            continue;
        }
        if (tok_equal(tok, "[")) {
            Token *start = tok;
            Node *idx = expr(&tok, tok->next);
            tok = tok_skip(tok, "]");
            node = new_unary(ND_DEREF, new_add(node, idx, start), start);
            continue;
        }
        if (tok_equal(tok, ".")) {
            node = struct_ref(node, tok->next);
            tok = tok->next->next;
            continue;
        }
        if (tok_equal(tok, "->")) {
            node = new_unary(ND_DEREF, node, tok);
            node = struct_ref(node, tok->next);
            tok = tok->next->next;
            continue;
        }
        if (tok_equal(tok, "++")) {
            node = new_inc_dec(node, tok, 1);
            tok = tok->next;
            continue;
        }
        if (tok_equal(tok, "--")) {
            node = new_inc_dec(node, tok, -1);
            tok = tok->next;
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *funcall(Token **rest, Token *tok, Node *fn)
{
    add_type(fn);
    if (fn->ty->kind != TY_FUNC && (fn->ty->kind != TY_PTR || fn->ty->base->kind != TY_FUNC))
        error_tok(fn->tok, "not a function");
    Type *ty = fn->ty->kind == TY_FUNC ? fn->ty : fn->ty->base;
    Type *param_ty = ty->params;

    Node head = {0};
    Node *cur = &head;
    while (!tok_equal(tok, ")")) {
        if (cur != &head) tok = tok_skip(tok, ",");
        Node *arg = assign(&tok, tok);
        add_type(arg);
        if (!param_ty && ty->is_prototyped && !ty->is_variadic) error_tok(tok, "too many arguments");
        if (param_ty) {
            if (param_ty->kind != TY_STRUCT && param_ty->kind != TY_UNION) arg = new_cast(arg, param_ty);
            param_ty = param_ty->next;
        } else if (is_integer(arg->ty) && arg->ty->size < 4) {
            arg = new_cast(arg, ty_int);
        } else if (arg->ty->kind == TY_ARRAY) {
            arg = new_cast(arg, pointer_to(arg->ty->base));
        } else if (arg->ty->kind == TY_FUNC) {
            arg = new_cast(arg, pointer_to(arg->ty));
        }
        cur = cur->next = arg;
    }
    if (param_ty) error_tok(tok, "too few arguments");
    *rest = tok_skip(tok, ")");

    Node *node = new_unary(ND_FUNCALL, fn, tok);
    node->func_ty = ty;
    node->ty = ty->return_ty;
    node->args = head.next;
    if (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION)
        node->ret_buffer = new_lvar("", node->ty);
    return node;
}

static Node *primary(Token **rest, Token *tok)
{
    Token *start = tok;

    if (tok_equal(tok, "(") && tok_equal(tok->next, "{")) {
        Node *node = new_node(ND_STMT_EXPR, tok);
        node->body = compound_stmt(&tok, tok->next->next)->body;
        *rest = tok_skip(tok, ")");
        return node;
    }
    if (tok_equal(tok, "(")) {
        Node *node = expr(&tok, tok->next);
        *rest = tok_skip(tok, ")");
        return node;
    }
    if (tok_equal(tok, "sizeof") && tok_equal(tok->next, "(") && is_typename(tok->next->next)) {
        Type *ty = typename_(&tok, tok->next->next);
        *rest = tok_skip(tok, ")");
        if (ty->size < 0) error_tok(start, "sizeof of an incomplete type");
        return new_unsigned_num(ty->size, start);
    }
    if (tok_equal(tok, "sizeof")) {
        Node *node = unary(rest, tok->next);
        add_type(node);
        if (node->ty->size < 0) error_tok(start, "sizeof of an incomplete type");
        return new_unsigned_num(node->ty->size, tok);
    }
    if (tok_equal(tok, "_Alignof") && tok_equal(tok->next, "(") && is_typename(tok->next->next)) {
        Type *ty = typename_(&tok, tok->next->next);
        *rest = tok_skip(tok, ")");
        return new_unsigned_num(ty->align, tok);
    }
    if (tok_equal(tok, "_Alignof")) {
        Node *node = unary(rest, tok->next);
        add_type(node);
        return new_unsigned_num(node->ty->align, tok);
    }
    if (tok_equal(tok, "__builtin_offsetof")) {
        tok = tok_skip(tok->next, "(");
        Type *ty = typename_(&tok, tok);
        tok = tok_skip(tok, ",");
        int off = 0;
        for (;;) {
            Member *mem = get_struct_member(ty, tok);
            if (!mem) error_tok(tok, "no such member");
            off += mem->offset;
            ty = mem->ty;
            if (mem->name) tok = tok->next;
            if (tok_equal(tok, ".")) { tok = tok->next; continue; }
            if (tok_equal(tok, "[")) {
                int i = const_expr(&tok, tok->next);
                tok = tok_skip(tok, "]");
                off += ty->base->size * i;
                ty = ty->base;
                if (tok_equal(tok, ".")) { tok = tok->next; continue; }
            }
            break;
        }
        *rest = tok_skip(tok, ")");
        return new_unsigned_num(off, start);
    }

    if (tok->kind == TK_IDENT) {
        VarScope *sc = find_var(tok);
        *rest = tok->next;
        if (sc) {
            if (sc->var) return new_var_node(sc->var, tok);
            if (sc->enum_ty) return new_num(sc->enum_val, tok);
        }
        if (tok_equal(tok->next, "("))
            error_tok(tok, "implicit declaration of function '%.*s'", tok->len, tok->loc);
        error_tok(tok, "undefined variable '%.*s'", tok->len, tok->loc);
    }

    if (tok->kind == TK_STR) {
        Obj *var = new_string_literal(tok->str, tok->str_len, tok->ty);
        *rest = tok->next;
        return new_var_node(var, tok);
    }

    if (tok->kind == TK_NUM || tok->kind == TK_CHAR) {
        Node *node = new_num(tok->val, tok);
        node->ty = tok->ty ? tok->ty : ty_int;
        *rest = tok->next;
        return node;
    }

    error_tok(tok, "expected an expression");
    return NULL;
}

static Token *parse_typedef(Token *tok, Type *basety)
{
    int first = 1;
    while (!tok_consume(&tok, tok, ";")) {
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        Type *ty = declarator(&tok, tok, basety);
        if (!ty->name) error_tok(ty->name_pos, "typedef name omitted");
        push_scope(get_ident(ty->name))->type_def = ty;
    }
    return tok;
}

static void resolve_goto_labels(void)
{
    for (Node *x = gotos; x; x = x->goto_next) {
        for (Node *y = labels; y; y = y->goto_next) {
            if (!strcmp(x->label, y->label)) {
                x->unique_label = y->unique_label;
                break;
            }
        }
        if (!x->unique_label) error_tok(x->tok->next, "use of undeclared label");
    }
    gotos = labels = NULL;
}

static Obj *find_func(char *name)
{
    Scope *sc = scope;
    while (sc->next) sc = sc->next;
    VarScope *sc2 = map_get(&sc->vars, name);
    if (sc2 && sc2->var && sc2->var->is_function) return sc2->var;
    return NULL;
}

static Token *function(Token *tok, Type *basety, VarAttr *attr)
{
    Type *ty = declarator(&tok, tok, basety);
    if (!ty->name) error_tok(ty->name_pos, "function name omitted");
    char *name = get_ident(ty->name);

    Obj *fn = find_func(name);
    if (fn) {
        if (!fn->is_function) error_tok(tok, "redeclared as a different kind of symbol");
        if (fn->is_definition && tok_equal(tok, "{")) error_tok(tok, "redefinition of %s", name);
        if (!fn->is_static && attr->is_static && tok_equal(tok, "{")) fn->is_static = 1;
        fn->is_definition = fn->is_definition || tok_equal(tok, "{");
        if (tok_equal(tok, "{") || !fn->ty->is_prototyped) fn->ty = ty;
    } else {
        fn = new_gvar(name, ty);
        fn->is_function = 1;
        fn->is_definition = tok_equal(tok, "{");
        fn->is_static = attr->is_static || (attr->is_inline && !attr->is_extern);
        fn->is_inline = attr->is_inline;
    }
    if (attr->is_static) fn->is_static = 1;

    if (tok_consume(&tok, tok, ";")) return tok;

    current_fn = fn;
    locals = NULL;
    enter_scope();

    /* hidden pointer for struct returns comes first */
    Obj *params_head = NULL;
    Obj **pp = &params_head;
    if (ty->return_ty->kind == TY_STRUCT || ty->return_ty->kind == TY_UNION) {
        Obj *v = new_lvar("__retptr", pointer_to(ty->return_ty));
        v->is_param = 1;
        *pp = v;
        pp = &v->next;
        locals = NULL;
    }
    Obj *param_list = NULL, **pl = &param_list;
    for (Type *t = ty->params; t; t = t->next) {
        if (!t->name) error_tok(ty->name_pos, "parameter name omitted");
        Obj *v = new_lvar(get_ident(t->name), t);
        v->is_param = 1;
        locals = NULL;
        *pl = v;
        pl = &v->next;
    }
    /* params list: retptr (if any) then declared params, in order */
    *pp = param_list;
    fn->params = params_head;

    tok = tok_skip(tok, "{");
    /* __func__ */
    {
        Obj *v = new_string_literal(fn->name, strlen(fn->name) + 1, array_of(ty_char, strlen(fn->name) + 1));
        push_scope("__func__")->var = v;
        push_scope("__FUNCTION__")->var = v;
    }
    fn->body = compound_stmt(&tok, tok);
    fn->locals = locals;
    leave_scope();
    resolve_goto_labels();
    current_fn = NULL;
    return tok;
}

static Token *global_variable(Token *tok, Type *basety, VarAttr *attr)
{
    int first = 1;
    while (!tok_consume(&tok, tok, ";")) {
        if (!first) tok = tok_skip(tok, ",");
        first = 0;
        Type *ty = declarator(&tok, tok, basety);
        if (!ty->name) error_tok(ty->name_pos, "variable name omitted");
        char *name = get_ident(ty->name);

        /* merge with an earlier declaration of the same name */
        Obj *var = map_get(&global_names, name);
        if (var && !var->is_function) {
            if (attr->is_extern) continue;
            if (tok_equal(tok, "=")) {
                if (var->init_data) error_tok(ty->name, "redefinition of '%s'", name);
                var->ty = ty;
            } else if (var->is_definition) {
                if (var->ty->kind == TY_ARRAY && var->ty->array_len < 0) var->ty = ty;
                continue;
            } else {
                var->ty = ty;
            }
        } else {
            var = new_gvar(name, ty);
            map_put(&global_names, name, var);
        }
        var->is_definition = !attr->is_extern;
        var->is_static = attr->is_static;
        if (attr->align) var->align = attr->align;
        if (tok_equal(tok, "=")) gvar_initializer(&tok, tok->next, var);
        else if (!attr->is_extern) var->is_tentative = 1;
    }
    return tok;
}

static int is_function(Token *tok)
{
    if (tok_equal(tok, ";")) return 0;
    Type dummy = {0};
    Type *ty = declarator(&tok, tok, &dummy);
    return ty->kind == TY_FUNC;
}

/* Remove duplicate entries for the same global (earlier declarations). */
static Obj *dedup_globals(Obj *prog)
{
    Map seen = {0};
    Obj head = {0};
    Obj *cur = &head;
    /* the list is in reverse order of appearance: keep the latest entry,
     * which carries the definition if there is one */
    for (Obj *o = prog; o; o = o->next) {
        if (o->name[0] != '.' && map_get(&seen, o->name)) continue;
        if (o->name[0] != '.') map_put(&seen, o->name, o);
        cur = cur->next = o;
    }
    cur->next = NULL;
    return head.next;
}

Obj *parse(Token *tok)
{
    /* a fresh parser state for every translation unit */
    globals = NULL;
    locals = NULL;
    memset(&global_scope, 0, sizeof global_scope);
    scope = &global_scope;
    memset(&global_names, 0, sizeof global_names);
    current_fn = NULL;
    gotos = labels = NULL;
    brk_label = cont_label = NULL;
    current_switch = NULL;
    while (tok->kind != TK_EOF) {
        if (tok_equal(tok, ";")) { tok = tok->next; continue; }
        if (tok_equal(tok, "_Static_assert")) {
            tok = tok_skip(tok->next, "(");
            int v = const_expr(&tok, tok);
            if (tok_equal(tok, ",")) tok = tok->next->next;
            tok = tok_skip(tok_skip(tok, ")"), ";");
            if (!v) error_tok(tok, "static assertion failed");
            continue;
        }
        if (tok_equal(tok, "asm") || tok_equal(tok, "__asm__"))
            error_tok(tok, "top-level asm is not supported; put it in a .S file");
        VarAttr attr = {0};
        Type *basety = declspec(&tok, tok, &attr);
        if (attr.is_typedef) {
            tok = parse_typedef(tok, basety);
            continue;
        }
        if (is_function(tok)) {
            tok = function(tok, basety, &attr);
            continue;
        }
        tok = global_variable(tok, basety, &attr);
    }
    /* functions declared in a block scope that are defined later share
     * an Obj with the file-scope one via find_func; drop duplicates */
    for (Obj *v = globals; v; v = v->next) {
        if (v->is_function && v->name[0] != '.') {
            Obj *f = find_func(v->name);
            if (f && f != v && f->is_definition) v->is_definition = 0;
        }
    }
    return dedup_globals(globals);
}
