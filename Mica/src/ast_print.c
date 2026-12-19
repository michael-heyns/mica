/* ast_print.c - readable text dump of the syntax tree.
   Expressions print as S-expressions, e.g.  (= var1 (+ a 1)). */
#include "ast.h"

static const char* const kBaseNames[] =
{
    "void", "bool", "float", "char", "int",
    "int8", "uint8", "int16", "uint16",
    "int32", "uint32", "int64", "uint64"
};

static int g_show_types = 0;     /* set by ast_dump_unit */

static void indent(FILE* out, int level)
{
    int i;
    for (i = 0; i < level; i++)
    {
        fputs("  ", out);
    }
}

static void print_type(FILE* out, const TypeRef* t)
{
    int i;
    if (t->is_const)
    {
        fputs("const ", out);
    }
    if (t->is_volatile)
    {
        fputs("volatile ", out);
    }
    if (t->base == BT_CLASS)     { fputs(t->class_name, out); }
    else if (t->base == BT_NULL) { fputs("null", out); }
    else if (t->base == BT_FUNC) { fputs("function", out); }
    else                         { fputs(kBaseNames[t->base], out); }
    for (i = 0; i < t->pointers; i++)
    {
        fputc('*', out);
    }
}

static void print_expr_node(FILE* out, const Expr* e);

/* Prints the expression; with --dump-typed also ":type" after it. */
static void print_expr(FILE* out, const Expr* e)
{
    print_expr_node(out, e);
    if (g_show_types && e->sem_type != NULL)
    {
        fputc(':', out);
        print_type(out, e->sem_type);
    }
}

static void print_expr_list(FILE* out, Expr* const* list, int count)
{
    int i;
    for (i = 0; i < count; i++)
    {
        fputc(' ', out);
        print_expr(out, list[i]);
    }
}

static void print_expr_node(FILE* out, const Expr* e)
{
    switch (e->kind)
    {
    case EX_INT: case EX_FLOAT: case EX_CHAR: case EX_STRING:
    case EX_BOOL: case EX_IDENT:
        fputs(e->text, out);
        break;
    case EX_NULL:
        fputs("null", out);
        break;
    case EX_THIS:
        fputs("this", out);
        break;
    case EX_UNARY:
        fprintf(out, "(%s ", token_text(e->op));
        print_expr(out, e->a);
        fputc(')', out);
        break;
    case EX_POSTFIX:
        fprintf(out, "(post%s ", token_text(e->op));
        print_expr(out, e->a);
        fputc(')', out);
        break;
    case EX_BINARY:
    case EX_ASSIGN:
        fprintf(out, "(%s ", token_text(e->op));
        print_expr(out, e->a);
        fputc(' ', out);
        print_expr(out, e->b);
        fputc(')', out);
        break;
    case EX_COND:
        fputs("(?: ", out);
        print_expr(out, e->a);
        fputc(' ', out);
        print_expr(out, e->b);
        fputc(' ', out);
        print_expr(out, e->c);
        fputc(')', out);
        break;
    case EX_CALL:
        fputs("(call ", out);
        print_expr(out, e->a);
        print_expr_list(out, e->args, e->nargs);
        fputc(')', out);
        break;
    case EX_INDEX:
        fputs("(index ", out);
        print_expr(out, e->a);
        fputc(' ', out);
        print_expr(out, e->b);
        fputc(')', out);
        break;
    case EX_MEMBER:
        fputs("(. ", out);
        print_expr(out, e->a);
        fprintf(out, " %s)", e->text);
        break;
    case EX_CAST:
        fputs("(cast ", out);
        print_type(out, e->type);
        fputc(' ', out);
        print_expr(out, e->a);
        fputc(')', out);
        break;
    case EX_SIZEOF:
        fputs("(sizeof ", out);
        if (e->type != NULL)
        {
            print_type(out, e->type);
        }
        else
        {
            print_expr(out, e->a);
        }
        fputc(')', out);
        break;
    case EX_NEW:
        fprintf(out, "(new %s", e->text);
        print_expr_list(out, e->args, e->nargs);
        fputc(')', out);
        break;
    }
}

static const char* access_text(Access a)
{
    return a == ACC_PUBLIC ? "public" : "private";
}

static void print_var(FILE* out, const VarDecl* v)
{
    print_type(out, v->type);
    fprintf(out, " %s", v->name);
    if (v->is_array)
    {
        fputc('[', out);
        if (v->array_size != NULL)
        {
            print_expr(out, v->array_size);
        }
        fputc(']', out);
    }
    if (v->at_address != NULL)
    {
        fputs(" at ", out);
        print_expr(out, v->at_address);
    }
    if (v->is_object)
    {
        fputs(" object(", out);
        if (v->nctor_args > 0)
        {
            int i;
            for (i = 0; i < v->nctor_args; i++)
            {
                if (i > 0)
                {
                    fputs(", ", out);
                }
                print_expr(out, v->ctor_args[i]);
            }
        }
        fputc(')', out);
    }
    if (v->init != NULL)
    {
        fputs(" = ", out);
        print_expr(out, v->init);
    }
    if (v->has_init_list)
    {
        int i;
        fputs(" = {", out);
        for (i = 0; i < v->ninit; i++)
        {
            fputs(i > 0 ? ", " : "", out);
            print_expr(out, v->init_list[i]);
        }
        fputc('}', out);
    }
}

static void print_stmt(FILE* out, const Stmt* s, int level);

static void print_child(FILE* out, const char* label, const Stmt* s, int level)
{
    indent(out, level);
    fprintf(out, "%s\n", label);
    print_stmt(out, s, level + 1);
}

static void print_stmt(FILE* out, const Stmt* s, int level)
{
    int i;

    indent(out, level);
    switch (s->kind)
    {
    case ST_BLOCK:
        fputs("block\n", out);
        for (i = 0; i < s->nstmts; i++)
        {
            print_stmt(out, s->stmts[i], level + 1);
        }
        break;
    case ST_VAR:
        fputs("var ", out);
        print_var(out, s->var);
        fputc('\n', out);
        break;
    case ST_IF:
        fputs("if ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        print_child(out, "then", s->body, level + 1);
        if (s->else_body != NULL)
        {
            print_child(out, "else", s->else_body, level + 1);
        }
        break;
    case ST_WHILE:
        fputs("while ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        print_stmt(out, s->body, level + 1);
        break;
    case ST_DO:
        fputs("do-while ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        print_stmt(out, s->body, level + 1);
        break;
    case ST_FOR:
        fputs("for\n", out);
        if (s->init != NULL)
        {
            print_child(out, "init", s->init, level + 1);
        }
        if (s->expr != NULL)
        {
            indent(out, level + 1);
            fputs("cond ", out);
            print_expr(out, s->expr);
            fputc('\n', out);
        }
        if (s->step != NULL)
        {
            indent(out, level + 1);
            fputs("step ", out);
            print_expr(out, s->step);
            fputc('\n', out);
        }
        print_child(out, "body", s->body, level + 1);
        break;
    case ST_SWITCH:
        fputs("switch ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        for (i = 0; i < s->nsections; i++)
        {
            const SwitchSection* sec = s->sections[i];
            int                  j;

            indent(out, level + 1);
            fputs("section", out);
            for (j = 0; j < sec->nlabels; j++)
            {
                fputs(" case ", out);
                print_expr(out, sec->labels[j]);
            }
            if (sec->has_default)
            {
                fputs(" default", out);
            }
            fputc('\n', out);
            for (j = 0; j < sec->nstmts; j++)
            {
                print_stmt(out, sec->stmts[j], level + 2);
            }
        }
        break;
    case ST_RETURN:
        fputs("return", out);
        if (s->expr != NULL)
        {
            fputc(' ', out);
            print_expr(out, s->expr);
        }
        fputc('\n', out);
        break;
    case ST_BREAK:
        fputs("break\n", out);
        break;
    case ST_CONTINUE:
        fputs("continue\n", out);
        break;
    case ST_DELETE:
        fputs("delete ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        break;
    case ST_EXPR:
        fputs("expr ", out);
        print_expr(out, s->expr);
        fputc('\n', out);
        break;
    case ST_EMPTY:
        fputs("empty\n", out);
        break;
    case ST_CRITICAL:
        fputs("critical\n", out);
        print_stmt(out, s->body, level + 1);
        break;
    }
}

static void print_func(FILE* out, const FuncDecl* f, int level)
{
    static const char* const kinds[] = { "function", "method", "ctor", "dtor", "extern" };
    int i;

    indent(out, level);
    if (f->kind != FK_EXTERN)
    {
        fprintf(out, "%s ", access_text(f->access));
    }
    if (f->is_interrupt)
    {
        fputs("interrupt ", out);
    }
    fprintf(out, "%s ", kinds[f->kind]);
    if (f->header != NULL)
    {
        fprintf(out, "\"%s\" ", f->header);
    }
    if (f->ret != NULL)
    {
        print_type(out, f->ret);
        fputc(' ', out);
    }
    fprintf(out, "%s%s(", f->kind == FK_DTOR ? "~" : "", f->name);
    for (i = 0; i < f->nparams; i++)
    {
        const Param* pr = f->params[i];
        fputs(i > 0 ? ", " : "", out);
        print_type(out, pr->type);
        if (pr->name != NULL)
        {
            fprintf(out, " %s", pr->name);
        }
        if (pr->is_array)
        {
            fputs("[]", out);
        }
    }
    if (f->variadic)
    {
        fputs(f->nparams > 0 ? ", ..." : "...", out);
    }
    fputs(")\n", out);
    if (f->body != NULL)
    {
        print_stmt(out, f->body, level + 1);
    }
}

void ast_dump_unit(FILE* out, const Unit* unit, int show_types)
{
    int i, j;

    g_show_types = show_types;
    fprintf(out, "unit %s\n", unit->filename);
    for (i = 0; i < unit->nitems; i++)
    {
        const TopItem* item = unit->items[i];
        switch (item->kind)
        {
        case TOP_CLASS:
            fprintf(out, "  %s class %s\n", access_text(item->cls->access), item->cls->name);
            for (j = 0; j < item->cls->nmembers; j++)
            {
                const Member* m = item->cls->members[j];
                if (m->kind == MEM_FIELD)
                {
                    fprintf(out, "    %s field ", access_text(m->field->access));
                    print_var(out, m->field);
                    fputc('\n', out);
                }
                else
                {
                    print_func(out, m->func, 2);
                }
            }
            break;
        case TOP_FUNC:
            print_func(out, item->func, 1);
            break;
        case TOP_VAR:
            fprintf(out, "  %s global ", access_text(item->var->access));
            print_var(out, item->var);
            fputc('\n', out);
            break;
        }
    }
}
