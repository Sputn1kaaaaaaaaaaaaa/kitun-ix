/* Code generator: typed AST -> i386 AT&T assembly (cdecl, non-PIC).
 *
 * A simple stack machine: every expression leaves its value in %eax
 * (for structs and arrays: their address). Binary operators evaluate the
 * right side first, push it, evaluate the left side and pop into %ecx.
 */
#include "cc.h"

static Buf *out;
static Obj *current_fn;
static int label_count;
static char *return_label;

static void emit(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    buf_putc(out, '\t');
    buf_puts(out, line);
    buf_putc(out, '\n');
}

static void emit_label(const char *name)
{
    buf_puts(out, name);
    buf_puts(out, ":\n");
}

static int count(void)
{
    return label_count++;
}

static void gen_expr(Node *node);
static void gen_stmt(Node *node);

static void push(void) { emit("pushl %%eax"); }
static void pop(const char *reg) { emit("popl %s", reg); }

static int is_aggregate(Type *ty)
{
    return ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_ARRAY;
}

/* Copy `size` bytes from (%eax) to (%ecx); leaves the destination in %eax. */
static void copy_bytes(int size)
{
    emit("pushl %%esi");
    emit("pushl %%edi");
    emit("movl %%eax, %%esi");
    emit("movl %%ecx, %%edi");
    emit("movl $%d, %%ecx", size);
    emit("rep movsb");
    emit("leal -%d(%%edi), %%eax", size);
    emit("popl %%edi");
    emit("popl %%esi");
}

/* Compute the address of an lvalue into %eax. */
static void gen_addr(Node *node)
{
    switch (node->kind) {
    case ND_VAR:
        if (node->var->is_local) emit("leal %d(%%ebp), %%eax", node->var->offset);
        else emit("movl $%s, %%eax", node->var->name);
        return;
    case ND_DEREF:
        gen_expr(node->lhs);
        return;
    case ND_COMMA:
        gen_expr(node->lhs);
        gen_addr(node->rhs);
        return;
    case ND_MEMBER:
        gen_addr(node->lhs);
        if (node->member->offset) emit("addl $%d, %%eax", node->member->offset);
        return;
    case ND_FUNCALL:
    case ND_ASSIGN:
    case ND_COND:
    case ND_STMT_EXPR:
        if (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION) {
            gen_expr(node);
            return;
        }
        break;
    default:
        break;
    }
    error_tok(node->tok, "not an lvalue");
}

/* Load a value of type ty from the address in %eax. */
static void load(Type *ty)
{
    if (is_aggregate(ty) || ty->kind == TY_FUNC) return;
    if (ty->size == 1) emit(ty->is_unsigned ? "movzbl (%%eax), %%eax" : "movsbl (%%eax), %%eax");
    else if (ty->size == 2) emit(ty->is_unsigned ? "movzwl (%%eax), %%eax" : "movswl (%%eax), %%eax");
    else emit("movl (%%eax), %%eax");
}

/* Store %eax to the address on top of the stack. */
static void store(Type *ty)
{
    pop("%ecx");
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        copy_bytes(ty->size);
        return;
    }
    if (ty->size == 1) emit("movb %%al, (%%ecx)");
    else if (ty->size == 2) emit("movw %%ax, (%%ecx)");
    else emit("movl %%eax, (%%ecx)");
}

static void cast(Type *from, Type *to)
{
    if (to->kind == TY_VOID) return;
    if (to->kind == TY_BOOL) {
        emit("cmpl $0, %%eax");
        emit("setne %%al");
        emit("movzbl %%al, %%eax");
        return;
    }
    if (!is_integer(to)) return;
    if (from->kind == to->kind && from->is_unsigned == to->is_unsigned && from->size == to->size) return;
    if (to->size == 1) emit(to->is_unsigned ? "movzbl %%al, %%eax" : "movsbl %%al, %%eax");
    else if (to->size == 2) emit(to->is_unsigned ? "movzwl %%ax, %%eax" : "movswl %%ax, %%eax");
}

static void gen_funcall(Node *node)
{
    int nargs = 0;
    for (Node *a = node->args; a; a = a->next) nargs++;
    Node **args = xmalloc(sizeof(Node *) * (nargs ? nargs : 1));
    int i = 0;
    for (Node *a = node->args; a; a = a->next) args[i++] = a;

    int stack = 0;
    for (i = nargs - 1; i >= 0; i--) {
        Node *arg = args[i];
        Type *ty = arg->ty;
        if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
            int sz = align_to(ty->size, 4);
            gen_expr(arg);
            emit("subl $%d, %%esp", sz);
            emit("pushl %%esi");
            emit("pushl %%edi");
            emit("movl %%eax, %%esi");
            emit("leal 8(%%esp), %%edi");
            emit("movl $%d, %%ecx", ty->size);
            emit("rep movsb");
            emit("popl %%edi");
            emit("popl %%esi");
            stack += sz;
        } else {
            gen_expr(arg);
            push();
            stack += 4;
        }
    }
    free(args);

    if (node->ret_buffer) {
        emit("leal %d(%%ebp), %%eax", node->ret_buffer->offset);
        push();
    }

    Node *fn = node->lhs;
    if (fn->kind == ND_VAR && fn->var->ty->kind == TY_FUNC) {
        emit("call %s", fn->var->name);
    } else {
        gen_expr(fn);
        emit("call *%%eax");
    }
    if (stack) emit("addl $%d, %%esp", stack);

    Type *rt = node->ty;
    if (node->ret_buffer) {
        emit("leal %d(%%ebp), %%eax", node->ret_buffer->offset);
    } else if (rt->kind == TY_BOOL) {
        emit("movzbl %%al, %%eax");
    } else if (is_integer(rt) && rt->size == 1) {
        emit(rt->is_unsigned ? "movzbl %%al, %%eax" : "movsbl %%al, %%eax");
    } else if (is_integer(rt) && rt->size == 2) {
        emit(rt->is_unsigned ? "movzwl %%ax, %%eax" : "movswl %%ax, %%eax");
    }
}

static void gen_expr(Node *node)
{
    switch (node->kind) {
    case ND_NULL_EXPR:
        return;
    case ND_NUM:
        if (node->val == 0) emit("xorl %%eax, %%eax");
        else emit("movl $%d, %%eax", node->val);
        return;
    case ND_NEG:
        gen_expr(node->lhs);
        emit("negl %%eax");
        return;
    case ND_VAR:
    case ND_MEMBER:
        gen_addr(node);
        load(node->ty);
        return;
    case ND_DEREF:
        gen_expr(node->lhs);
        load(node->ty);
        return;
    case ND_ADDR:
        gen_addr(node->lhs);
        return;
    case ND_ASSIGN:
        gen_addr(node->lhs);
        push();
        gen_expr(node->rhs);
        store(node->ty);
        return;
    case ND_STMT_EXPR:
        for (Node *n = node->body; n; n = n->next) gen_stmt(n);
        return;
    case ND_COMMA:
        gen_expr(node->lhs);
        gen_expr(node->rhs);
        return;
    case ND_CAST:
        gen_expr(node->lhs);
        cast(node->lhs->ty, node->ty);
        return;
    case ND_MEMZERO:
        emit("pushl %%edi");
        emit("leal %d(%%ebp), %%edi", node->var->offset);
        emit("xorl %%eax, %%eax");
        emit("movl $%d, %%ecx", node->var->ty->size);
        emit("rep stosb");
        emit("popl %%edi");
        return;
    case ND_COND: {
        int c = count();
        gen_expr(node->cond);
        emit("cmpl $0, %%eax");
        emit("je .L.else.%d", c);
        gen_expr(node->then);
        emit("jmp .L.end.%d", c);
        buf_printf(out, ".L.else.%d:\n", c);
        gen_expr(node->els);
        buf_printf(out, ".L.end.%d:\n", c);
        return;
    }
    case ND_NOT:
        gen_expr(node->lhs);
        emit("cmpl $0, %%eax");
        emit("sete %%al");
        emit("movzbl %%al, %%eax");
        return;
    case ND_BITNOT:
        gen_expr(node->lhs);
        emit("notl %%eax");
        return;
    case ND_LOGAND: {
        int c = count();
        gen_expr(node->lhs);
        emit("cmpl $0, %%eax");
        emit("je .L.false.%d", c);
        gen_expr(node->rhs);
        emit("cmpl $0, %%eax");
        emit("je .L.false.%d", c);
        emit("movl $1, %%eax");
        emit("jmp .L.end.%d", c);
        buf_printf(out, ".L.false.%d:\n", c);
        emit("xorl %%eax, %%eax");
        buf_printf(out, ".L.end.%d:\n", c);
        return;
    }
    case ND_LOGOR: {
        int c = count();
        gen_expr(node->lhs);
        emit("cmpl $0, %%eax");
        emit("jne .L.true.%d", c);
        gen_expr(node->rhs);
        emit("cmpl $0, %%eax");
        emit("jne .L.true.%d", c);
        emit("xorl %%eax, %%eax");
        emit("jmp .L.end.%d", c);
        buf_printf(out, ".L.true.%d:\n", c);
        emit("movl $1, %%eax");
        buf_printf(out, ".L.end.%d:\n", c);
        return;
    }
    case ND_FUNCALL:
        gen_funcall(node);
        return;
    default:
        break;
    }

    /* binary operators: lhs in %eax, rhs in %ecx */
    if (node->rhs->kind == ND_NUM && node->kind != ND_DIV && node->kind != ND_MOD) {
        gen_expr(node->lhs);
        emit("movl $%d, %%ecx", node->rhs->val);
    } else {
        gen_expr(node->rhs);
        push();
        gen_expr(node->lhs);
        pop("%ecx");
    }

    int is_unsigned = node->lhs->ty->is_unsigned;
    switch (node->kind) {
    case ND_ADD: emit("addl %%ecx, %%eax"); return;
    case ND_SUB: emit("subl %%ecx, %%eax"); return;
    case ND_MUL: emit("imull %%ecx, %%eax"); return;
    case ND_DIV:
    case ND_MOD:
        if (node->ty->is_unsigned) {
            emit("xorl %%edx, %%edx");
            emit("divl %%ecx");
        } else {
            emit("cltd");
            emit("idivl %%ecx");
        }
        if (node->kind == ND_MOD) emit("movl %%edx, %%eax");
        return;
    case ND_BITAND: emit("andl %%ecx, %%eax"); return;
    case ND_BITOR: emit("orl %%ecx, %%eax"); return;
    case ND_BITXOR: emit("xorl %%ecx, %%eax"); return;
    case ND_SHL: emit("shll %%cl, %%eax"); return;
    case ND_SHR:
        emit(node->ty->is_unsigned ? "shrl %%cl, %%eax" : "sarl %%cl, %%eax");
        return;
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE:
        emit("cmpl %%ecx, %%eax");
        if (node->kind == ND_EQ) emit("sete %%al");
        else if (node->kind == ND_NE) emit("setne %%al");
        else if (node->kind == ND_LT) emit(is_unsigned ? "setb %%al" : "setl %%al");
        else emit(is_unsigned ? "setbe %%al" : "setle %%al");
        emit("movzbl %%al, %%eax");
        return;
    default:
        break;
    }
    error_tok(node->tok, "invalid expression");
}

static void gen_stmt(Node *node)
{
    switch (node->kind) {
    case ND_IF: {
        int c = count();
        gen_expr(node->cond);
        emit("cmpl $0, %%eax");
        emit("je .L.else.%d", c);
        gen_stmt(node->then);
        emit("jmp .L.end.%d", c);
        buf_printf(out, ".L.else.%d:\n", c);
        if (node->els) gen_stmt(node->els);
        buf_printf(out, ".L.end.%d:\n", c);
        return;
    }
    case ND_FOR: {
        int c = count();
        if (node->init) gen_stmt(node->init);
        buf_printf(out, ".L.begin.%d:\n", c);
        if (node->cond) {
            gen_expr(node->cond);
            emit("cmpl $0, %%eax");
            emit("je %s", node->brk_label);
        }
        gen_stmt(node->then);
        emit_label(node->cont_label);
        if (node->inc) gen_expr(node->inc);
        emit("jmp .L.begin.%d", c);
        emit_label(node->brk_label);
        return;
    }
    case ND_DO: {
        int c = count();
        buf_printf(out, ".L.begin.%d:\n", c);
        gen_stmt(node->then);
        emit_label(node->cont_label);
        gen_expr(node->cond);
        emit("cmpl $0, %%eax");
        emit("jne .L.begin.%d", c);
        emit_label(node->brk_label);
        return;
    }
    case ND_SWITCH:
        gen_expr(node->cond);
        for (Node *n = node->case_next; n; n = n->case_next) {
            if (n->case_begin == n->case_end) {
                emit("cmpl $%d, %%eax", n->case_begin);
                emit("je %s", n->label);
            } else {
                emit("movl %%eax, %%edx");
                emit("subl $%d, %%edx", n->case_begin);
                emit("cmpl $%d, %%edx", n->case_end - n->case_begin);
                emit("jbe %s", n->label);
            }
        }
        if (node->default_case) emit("jmp %s", node->default_case->label);
        emit("jmp %s", node->brk_label);
        gen_stmt(node->then);
        emit_label(node->brk_label);
        return;
    case ND_CASE:
        emit_label(node->label);
        gen_stmt(node->lhs);
        return;
    case ND_BLOCK:
        for (Node *n = node->body; n; n = n->next) gen_stmt(n);
        return;
    case ND_GOTO:
        emit("jmp %s", node->unique_label);
        return;
    case ND_LABEL:
        emit_label(node->unique_label);
        gen_stmt(node->lhs);
        return;
    case ND_RETURN:
        if (node->lhs) {
            gen_expr(node->lhs);
            Type *ty = node->lhs->ty;
            if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
                emit("pushl 8(%%ebp)");
                store(ty);
            }
        }
        emit("jmp %s", return_label);
        return;
    case ND_EXPR_STMT:
        gen_expr(node->lhs);
        return;
    default:
        break;
    }
    error_tok(node->tok, "invalid statement");
}

static void assign_lvar_offsets(Obj *prog)
{
    for (Obj *fn = prog; fn; fn = fn->next) {
        if (!fn->is_function || !fn->body) continue;
        int off = 8;
        for (Obj *p = fn->params; p; p = p->next) {
            p->offset = off;
            off += align_to(p->ty->size, 4);
        }
        int bottom = 0;
        for (Obj *var = fn->locals; var; var = var->next) {
            int a = var->align < 4 ? 4 : var->align;
            if (a > 16) a = 16;
            bottom += var->ty->size;
            bottom = align_to(bottom, a);
            var->offset = -bottom;
        }
        fn->stack_size = align_to(bottom, 16);
    }
}

static void emit_data(Obj *prog)
{
    for (Obj *var = prog; var; var = var->next) {
        if (var->is_function || !var->is_definition) continue;
        int size = var->ty->size;
        if (size < 0) fatal("storage size of '%s' isn't known", var->name);
        if (size == 0 && var->ty->kind == TY_ARRAY) size = var->ty->base->size > 0 ? var->ty->base->size : 1;
        int align = var->align;
        if (var->ty->kind == TY_ARRAY && size >= 16 && align < 16) align = 16;

        if (var->init_data) {
            buf_puts(out, var->is_rodata ? "\t.section .rodata\n" : "\t.data\n");
        } else {
            buf_puts(out, "\t.bss\n");
        }
        if (!var->is_static) buf_printf(out, "\t.globl %s\n", var->name);
        if (align > 1) buf_printf(out, "\t.align %d\n", align);
        emit_label(var->name);

        if (!var->init_data) {
            buf_printf(out, "\t.zero %d\n", size);
            continue;
        }
        Reloc *rel = var->rel;
        int pos = 0;
        while (pos < size) {
            if (rel && rel->offset == pos) {
                if (rel->addend) buf_printf(out, "\t.long %s%+d\n", *rel->label ? rel->label : "0", rel->addend);
                else buf_printf(out, "\t.long %s\n", rel->label);
                rel = rel->next;
                pos += 4;
                continue;
            }
            int end = pos;
            while (end < size && end - pos < 16 && !(rel && rel->offset == end)) end++;
            buf_puts(out, "\t.byte ");
            for (int i = pos; i < end; i++)
                buf_printf(out, i == pos ? "%d" : ",%d", (unsigned char)var->init_data[i]);
            buf_putc(out, '\n');
            pos = end;
        }
    }
}

static void emit_text(Obj *prog)
{
    for (Obj *fn = prog; fn; fn = fn->next) {
        if (!fn->is_function || !fn->is_definition || !fn->body) continue;
        if (fn->is_static && fn->is_inline && !fn->is_referenced) continue;

        buf_puts(out, "\t.text\n");
        if (!fn->is_static) buf_printf(out, "\t.globl %s\n", fn->name);
        emit_label(fn->name);
        current_fn = fn;
        return_label = format(".L.return.%d", count());

        emit("pushl %%ebp");
        emit("movl %%esp, %%ebp");
        if (fn->stack_size) emit("subl $%d, %%esp", fn->stack_size);

        gen_stmt(fn->body);

        if (!strcmp(fn->name, "main")) emit("xorl %%eax, %%eax");
        emit_label(return_label);
        Type *rt = fn->ty->return_ty;
        if (rt->kind == TY_STRUCT || rt->kind == TY_UNION) {
            emit("movl 8(%%ebp), %%eax");
            emit("leave");
            emit("ret $4");
        } else {
            emit("leave");
            emit("ret");
        }
    }
}

void codegen(Obj *prog, Buf *buf, const char *srcname)
{
    out = buf;
    buf_printf(out, "\t.file \"%s\"\n", srcname);
    assign_lvar_offsets(prog);
    emit_data(prog);
    emit_text(prog);
}
