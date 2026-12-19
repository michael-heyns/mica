/* parser.c - see parser.h */
#include "parser.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lexer.h"

#ifdef _MSC_VER
#define NORETURN __declspec(noreturn)
#else
#define NORETURN __attribute__((noreturn))
#endif

/* ======================================================================
   Session
   ====================================================================== */

void session_init(Session* s)
{
    arena_init(&s->arena);
    s->class_names = NULL;
    s->class_count = 0;
    s->class_cap   = 0;
    s->error_count = 0;
}

void session_free(Session* s)
{
    free((void*)s->class_names);
    arena_free(&s->arena);
    s->class_names = NULL;
    s->class_count = 0;
    s->class_cap   = 0;
}

static int session_has_class(const Session* s, const char* name, size_t length)
{
    int i;
    for (i = 0; i < s->class_count; i++)
    {
        if (strlen(s->class_names[i]) == length && memcmp(s->class_names[i], name, length) == 0)
        {
            return 1;
        }
    }
    return 0;
}

static void session_add_class(Session* s, const char* name, size_t length)
{
    if (s->class_count == s->class_cap)
    {
        int          new_cap = s->class_cap == 0 ? 16 : s->class_cap * 2;
        const char** names   = (const char**)realloc((void*)s->class_names,
                                                     (size_t)new_cap * sizeof(char*));
        if (names == NULL)
        {
            fprintf(stderr, "mica: fatal: out of memory\n");
            exit(3);
        }
        s->class_names = names;
        s->class_cap   = new_cap;
    }
    s->class_names[s->class_count++] = arena_strndup(&s->arena, name, length);
}

/* ======================================================================
   Token buffer
   ====================================================================== */

/* Lexes the whole file into a malloc'd array that always ends with TOK_EOF.
   Lexical errors are dropped from the stream; they are printed and counted
   only when 'report' is set. Caller frees the result. */
static Token* lex_all(const char* source, const char* filename, int report,
                      int* out_count, int* error_count)
{
    Lexer  lx;
    Token* toks = NULL;
    int    count = 0;
    int    cap   = 0;
    Token  t;

    lexer_init(&lx, source, filename);
    do
    {
        t = lexer_next(&lx);
        if (t.kind == TOK_ERROR)
        {
            if (report)
            {
                fprintf(stderr, "%s(%d,%d): error: %s: '%.*s'\n", filename, t.line, t.column,
                        t.error, (int)t.length, t.start);
                (*error_count)++;
            }
            continue;
        }
        if (count == cap)
        {
            int    new_cap = cap == 0 ? 256 : cap * 2;
            Token* grown   = (Token*)realloc(toks, (size_t)new_cap * sizeof(Token));
            if (grown == NULL)
            {
                fprintf(stderr, "mica: fatal: out of memory\n");
                exit(3);
            }
            toks = grown;
            cap  = new_cap;
        }
        toks[count++] = t;
    } while (t.kind != TOK_EOF);

    *out_count = count;
    return toks;
}

void session_scan_classes(Session* s, const char* source, const char* filename)
{
    int    count = 0;
    int    ignored = 0;
    int    i;
    Token* toks = lex_all(source, filename, 0, &count, &ignored);

    for (i = 0; i + 1 < count; i++)
    {
        if (toks[i].kind == TOK_KW_CLASS && toks[i + 1].kind == TOK_IDENT)
        {
            const Token* name = &toks[i + 1];
            if (session_has_class(s, name->start, name->length))
            {
                fprintf(stderr, "%s(%d,%d): error: class '%.*s' is already declared\n",
                        filename, name->line, name->column, (int)name->length, name->start);
                s->error_count++;
            }
            else
            {
                session_add_class(s, name->start, name->length);
            }
        }
    }
    free(toks);
}

/* ======================================================================
   Parser state and error handling
   ====================================================================== */

typedef struct Parser
{
    Session*     sess;
    Arena*       arena;
    const char*  filename;
    Token*       toks;
    int          count;
    int          pos;
    jmp_buf*     recover;      /* innermost recovery point */
    const char*  cur_class;    /* class being parsed, or NULL */
} Parser;

static const Token* cur(const Parser* p)
{
    return &p->toks[p->pos];
}

/* Looks n tokens ahead; never goes past the final TOK_EOF. */
static const Token* peek(const Parser* p, int n)
{
    int i = p->pos + n;
    if (i >= p->count)
    {
        i = p->count - 1;
    }
    return &p->toks[i];
}

static int check(const Parser* p, TokenKind k)
{
    return cur(p)->kind == k;
}

static const Token* advance(Parser* p)
{
    const Token* t = cur(p);
    if (t->kind != TOK_EOF)
    {
        p->pos++;
    }
    return t;
}

static int match(Parser* p, TokenKind k)
{
    if (check(p, k))
    {
        advance(p);
        return 1;
    }
    return 0;
}

static void describe(const Token* t, char* buf, size_t size)
{
    if (t->kind == TOK_EOF)
    {
        snprintf(buf, size, "end of file");
    }
    else
    {
        int n = (int)(t->length > 30 ? 30 : t->length);
        snprintf(buf, size, "'%.*s'%s", n, t->start, t->length > 30 ? "..." : "");
    }
}

static NORETURN void fail_at(Parser* p, const Token* t, const char* fmt, ...)
{
    va_list ap;
    char    msg[256];

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    fprintf(stderr, "%s(%d,%d): error: %s\n", p->filename, t->line, t->column, msg);
    p->sess->error_count++;
    longjmp(*p->recover, 1);
}

static NORETURN void fail_expected(Parser* p, const char* what)
{
    char found[80];
    describe(cur(p), found, sizeof found);
    fail_at(p, cur(p), "expected %s but found %s", what, found);
}

static const Token* expect(Parser* p, TokenKind k, const char* what)
{
    if (!check(p, k))
    {
        fail_expected(p, what);
    }
    return advance(p);
}

static const char* copy_token_text(Parser* p, const Token* t)
{
    return arena_strndup(p->arena, t->start, t->length);
}

/* ---- error recovery ---------------------------------------------------
   After an error, skip to a safe place: past the next ';' at the same
   nesting level, past a complete { } block, or just before a '}' that closes
   the construct we are in. */
static void synchronize(Parser* p)
{
    int depth = 0;
    while (!check(p, TOK_EOF))
    {
        TokenKind k = cur(p)->kind;
        if (k == TOK_P_SEMI && depth == 0)
        {
            advance(p);
            return;
        }
        if (k == TOK_P_LBRACE)
        {
            depth++;
        }
        else if (k == TOK_P_RBRACE)
        {
            if (depth == 0)
            {
                return;
            }
            depth--;
            if (depth == 0)
            {
                advance(p);
                return;
            }
        }
        advance(p);
    }
}

typedef void* (*GuardFn)(Parser*);

/* Runs fn; if it reports an error, synchronizes and returns NULL. */
static void* guarded(Parser* p, GuardFn fn)
{
    jmp_buf        here;
    jmp_buf*       saved  = p->recover;
    void* volatile result = NULL;

    p->recover = &here;
    if (setjmp(here) == 0)
    {
        result = fn(p);
    }
    else
    {
        result = NULL;
        synchronize(p);
    }
    p->recover = saved;
    return result;
}

/* ======================================================================
   Node construction
   ====================================================================== */

static Expr* new_expr(Parser* p, ExprKind kind, const Token* at)
{
    Expr* e  = (Expr*)arena_alloc(p->arena, sizeof(Expr));
    e->kind   = kind;
    e->line   = at->line;
    e->column = at->column;
    return e;
}

static Stmt* new_stmt(Parser* p, StmtKind kind, const Token* at)
{
    Stmt* s  = (Stmt*)arena_alloc(p->arena, sizeof(Stmt));
    s->kind   = kind;
    s->line   = at->line;
    s->column = at->column;
    return s;
}

/* ======================================================================
   Types
   ====================================================================== */

static int is_builtin_type_token(TokenKind k)
{
    return k >= TOK_KW_VOID && k <= TOK_KW_UINT64;
}

static int is_class_token(const Parser* p, const Token* t)
{
    return t->kind == TOK_IDENT && session_has_class(p->sess, t->start, t->length);
}

/* An identifier that is only a keyword in some positions ('at', 'interrupt'). */
static int is_word(const Token* t, const char* word)
{
    return t->kind == TOK_IDENT && t->length == strlen(word) && memcmp(t->start, word, t->length) == 0;
}

/* Does the token n ahead begin a type? Class names count because pass 1
   already collected them. */
static int starts_type(const Parser* p, int n)
{
    const Token* t = peek(p, n);
    return t->kind == TOK_KW_CONST || t->kind == TOK_KW_VOLATILE || is_builtin_type_token(t->kind) ||
           is_class_token(p, t);
}

static TypeRef* parse_type(Parser* p)
{
    TypeRef*     ty = (TypeRef*)arena_alloc(p->arena, sizeof(TypeRef));
    const Token* t;

    ty->line   = cur(p)->line;
    ty->column = cur(p)->column;
    for (;;)                                 /* 'const' and 'volatile', in either order */
    {
        if (match(p, TOK_KW_CONST))         { ty->is_const = 1; }
        else if (match(p, TOK_KW_VOLATILE)) { ty->is_volatile = 1; }
        else                                { break; }
    }

    t = cur(p);
    if (is_builtin_type_token(t->kind))
    {
        ty->base = (BaseKind)(t->kind - TOK_KW_VOID);
        advance(p);
    }
    else if (t->kind == TOK_IDENT)
    {
        if (!is_class_token(p, t))
        {
            fail_at(p, t, "unknown type '%.*s'", (int)t->length, t->start);
        }
        ty->base       = BT_CLASS;
        ty->class_name = copy_token_text(p, t);
        advance(p);
    }
    else
    {
        fail_expected(p, "a type");
    }

    while (match(p, TOK_P_STAR))
    {
        ty->pointers++;
    }
    return ty;
}

/* ======================================================================
   Expressions
   ====================================================================== */

static Expr* parse_expr(Parser* p);
static Expr* parse_unary(Parser* p);

static int binary_prec(TokenKind k)
{
    switch (k)
    {
    case TOK_P_OROR:                                             return 1;
    case TOK_P_ANDAND:                                           return 2;
    case TOK_P_PIPE:                                             return 3;
    case TOK_P_CARET:                                            return 4;
    case TOK_P_AMP:                                              return 5;
    case TOK_P_EQ: case TOK_P_NE:                                return 6;
    case TOK_P_LT: case TOK_P_GT: case TOK_P_LE: case TOK_P_GE:  return 7;
    case TOK_P_SHL: case TOK_P_SHR:                              return 8;
    case TOK_P_PLUS: case TOK_P_MINUS:                           return 9;
    case TOK_P_STAR: case TOK_P_SLASH: case TOK_P_PERCENT:       return 10;
    default:                                                     return 0;
    }
}

static int is_assign_op(TokenKind k)
{
    switch (k)
    {
    case TOK_P_ASSIGN: case TOK_P_PLUS_ASSIGN: case TOK_P_MINUS_ASSIGN:
    case TOK_P_STAR_ASSIGN: case TOK_P_SLASH_ASSIGN: case TOK_P_PERCENT_ASSIGN:
    case TOK_P_AMP_ASSIGN: case TOK_P_PIPE_ASSIGN: case TOK_P_CARET_ASSIGN:
    case TOK_P_SHL_ASSIGN: case TOK_P_SHR_ASSIGN:
        return 1;
    default:
        return 0;
    }
}

static void parse_args(Parser* p, Expr*** out_args, int* out_count)
{
    PtrList list = { NULL, 0, 0 };

    if (!check(p, TOK_P_RPAREN))
    {
        do
        {
            ptrlist_push(p->arena, &list, parse_expr(p));
        } while (match(p, TOK_P_COMMA));
    }
    *out_args  = (Expr**)list.items;
    *out_count = list.count;
}

static Expr* parse_primary(Parser* p)
{
    const Token* t = cur(p);
    Expr*        e;

    switch (t->kind)
    {
    case TOK_IDENT:
        advance(p);
        e = new_expr(p, EX_IDENT, t);
        e->text = copy_token_text(p, t);
        return e;

    case TOK_KW_THIS:
        advance(p);
        return new_expr(p, EX_THIS, t);

    case TOK_KW_NULL:
        advance(p);
        return new_expr(p, EX_NULL, t);

    case TOK_KW_TRUE:
    case TOK_KW_FALSE:
        advance(p);
        e = new_expr(p, EX_BOOL, t);
        e->text = copy_token_text(p, t);
        return e;

    case TOK_INT_LITERAL:
    case TOK_FLOAT_LITERAL:
    case TOK_CHAR_LITERAL:
    case TOK_STRING_LITERAL:
        advance(p);
        e = new_expr(p, t->kind == TOK_INT_LITERAL   ? EX_INT
                      : t->kind == TOK_FLOAT_LITERAL ? EX_FLOAT
                      : t->kind == TOK_CHAR_LITERAL  ? EX_CHAR : EX_STRING, t);
        e->text = copy_token_text(p, t);
        return e;

    case TOK_P_LPAREN:
        advance(p);
        e = parse_expr(p);
        expect(p, TOK_P_RPAREN, "')'");
        return e;

    case TOK_KW_NEW:
    {
        const Token* name;
        advance(p);
        name = cur(p);
        if (name->kind != TOK_IDENT)
        {
            fail_expected(p, "a class name after 'new'");
        }
        if (!is_class_token(p, name))
        {
            fail_at(p, name, "unknown class '%.*s'", (int)name->length, name->start);
        }
        advance(p);
        e = new_expr(p, EX_NEW, t);
        e->text = copy_token_text(p, name);
        expect(p, TOK_P_LPAREN, "'(' after the class name in 'new'");
        parse_args(p, &e->args, &e->nargs);
        expect(p, TOK_P_RPAREN, "')'");
        return e;
    }

    default:
        fail_expected(p, "an expression");
    }
}

static Expr* parse_postfix(Parser* p)
{
    Expr* e = parse_primary(p);

    for (;;)
    {
        const Token* t = cur(p);
        Expr*        n;

        if (t->kind == TOK_P_LBRACKET)
        {
            advance(p);
            n = new_expr(p, EX_INDEX, t);
            n->a = e;
            n->b = parse_expr(p);
            expect(p, TOK_P_RBRACKET, "']'");
            e = n;
        }
        else if (t->kind == TOK_P_LPAREN)
        {
            advance(p);
            n = new_expr(p, EX_CALL, t);
            n->a = e;
            parse_args(p, &n->args, &n->nargs);
            expect(p, TOK_P_RPAREN, "')' after the arguments");
            e = n;
        }
        else if (t->kind == TOK_P_DOT)
        {
            const Token* name;
            advance(p);
            name = cur(p);
            if (name->kind != TOK_IDENT)
            {
                fail_expected(p, "a member name after '.'");
            }
            advance(p);
            n = new_expr(p, EX_MEMBER, t);
            n->a    = e;
            n->text = copy_token_text(p, name);
            e = n;
        }
        else if (t->kind == TOK_P_PLUSPLUS || t->kind == TOK_P_MINUSMINUS)
        {
            advance(p);
            n = new_expr(p, EX_POSTFIX, t);
            n->op = t->kind;
            n->a  = e;
            e = n;
        }
        else
        {
            return e;
        }
    }
}

static Expr* parse_unary(Parser* p)
{
    const Token* t = cur(p);
    Expr*        e;

    switch (t->kind)
    {
    case TOK_P_PLUS: case TOK_P_MINUS: case TOK_P_NOT: case TOK_P_TILDE:
    case TOK_P_PLUSPLUS: case TOK_P_MINUSMINUS: case TOK_P_AMP: case TOK_P_STAR:
        advance(p);
        e = new_expr(p, EX_UNARY, t);
        e->op = t->kind;
        e->a  = parse_unary(p);
        return e;

    case TOK_KW_SIZEOF:
        advance(p);
        e = new_expr(p, EX_SIZEOF, t);
        expect(p, TOK_P_LPAREN, "'(' after 'sizeof'");
        if (starts_type(p, 0))
        {
            e->type = parse_type(p);
        }
        else
        {
            e->a = parse_expr(p);
        }
        expect(p, TOK_P_RPAREN, "')'");
        return e;

    case TOK_P_LPAREN:
        if (starts_type(p, 1))
        {
            advance(p);
            e = new_expr(p, EX_CAST, t);
            e->type = parse_type(p);
            expect(p, TOK_P_RPAREN, "')' after the cast type");
            e->a = parse_unary(p);
            return e;
        }
        return parse_postfix(p);

    default:
        return parse_postfix(p);
    }
}

static Expr* parse_binary(Parser* p, int min_prec)
{
    Expr* left = parse_unary(p);

    for (;;)
    {
        const Token* op = cur(p);
        int          prec = binary_prec(op->kind);
        Expr*        n;

        if (prec == 0 || prec < min_prec)
        {
            return left;
        }
        advance(p);
        n = new_expr(p, EX_BINARY, op);
        n->op = op->kind;
        n->a  = left;
        n->b  = parse_binary(p, prec + 1);
        left  = n;
    }
}

static Expr* parse_conditional(Parser* p)
{
    Expr* c = parse_binary(p, 1);

    if (check(p, TOK_P_QUESTION))
    {
        const Token* q = advance(p);
        Expr*        n = new_expr(p, EX_COND, q);
        n->a = c;
        n->b = parse_expr(p);
        expect(p, TOK_P_COLON, "':' in the '?' expression");
        n->c = parse_conditional(p);
        return n;
    }
    return c;
}

static int is_assignable(const Expr* e)
{
    return e->kind == EX_IDENT || e->kind == EX_MEMBER || e->kind == EX_INDEX ||
           (e->kind == EX_UNARY && e->op == TOK_P_STAR);
}

static Expr* parse_expr(Parser* p)
{
    Expr* lhs = parse_conditional(p);

    if (is_assign_op(cur(p)->kind))
    {
        const Token* op = advance(p);
        Expr*        n;

        if (!is_assignable(lhs))
        {
            fail_at(p, op, "the left side of '%s' must be a variable, member, element or "
                           "dereference", token_text(op->kind));
        }
        n = new_expr(p, EX_ASSIGN, op);
        n->op = op->kind;
        n->a  = lhs;
        n->b  = parse_expr(p);
        return n;
    }
    return lhs;
}

/* ======================================================================
   Declarations
   ====================================================================== */

static Stmt* parse_block(Parser* p);

static void* guard_statement(Parser* p);   /* defined below */

/* Parses  '[' [expr] ']'  if present. */
static void parse_array_suffix(Parser* p, int* is_array, Expr** size)
{
    if (match(p, TOK_P_LBRACKET))
    {
        *is_array = 1;
        if (!check(p, TOK_P_RBRACKET))
        {
            *size = parse_expr(p);
        }
        expect(p, TOK_P_RBRACKET, "']'");
    }
}

typedef enum VarContext { VC_LOCAL, VC_GLOBAL, VC_FIELD } VarContext;

/* After the type: name, then array suffix / initialiser / constructor
   arguments, through the closing ';'. */
static VarDecl* parse_var_rest(Parser* p, TypeRef* type, VarContext ctx)
{
    VarDecl*     v = (VarDecl*)arena_alloc(p->arena, sizeof(VarDecl));
    const Token* name = expect(p, TOK_IDENT, "a variable name");
    int          is_class_value = (type->base == BT_CLASS && type->pointers == 0);

    v->type   = type;
    v->name   = copy_token_text(p, name);
    v->line   = name->line;
    v->column = name->column;

    if (type->base == BT_VOID && type->pointers == 0)
    {
        fail_at(p, name, "variable '%s' cannot have type 'void'", v->name);
    }

    if (check(p, TOK_P_LPAREN))
    {
        /* MyClass a(args);  */
        if (!is_class_value)
        {
            fail_expected(p, "';' (only class objects take constructor arguments)");
        }
        if (ctx == VC_FIELD)
        {
            fail_at(p, cur(p), "fields cannot pass constructor arguments; "
                               "construct them in the containing class's constructor");
        }
        advance(p);
        v->is_object = 1;
        parse_args(p, &v->ctor_args, &v->nctor_args);
        expect(p, TOK_P_RPAREN, "')' after the constructor arguments");
        expect(p, TOK_P_SEMI, "';' after the declaration");
        return v;
    }

    parse_array_suffix(p, &v->is_array, &v->array_size);

    /* 'at' is only a keyword here, so it can still be used as a name elsewhere */
    if (check(p, TOK_IDENT) && cur(p)->length == 2 && cur(p)->start[0] == 'a' && cur(p)->start[1] == 't')
    {
        if (ctx != VC_GLOBAL)
        {
            fail_at(p, cur(p), "only global variables can be placed at an address with 'at'");
        }
        advance(p);
        v->at_address = parse_conditional(p);      /* not an assignment: a following '=' is an (invalid) initialiser */
    }

    if (is_class_value)
    {
        if (v->is_array)
        {
            fail_at(p, name, "arrays of objects are not supported yet");
        }
        if (check(p, TOK_P_ASSIGN))
        {
            fail_at(p, cur(p), "objects are constructed with '%s %s(arguments);', not with '='",
                    type->class_name, v->name);
        }
        v->is_object = 1;        /* MyClass a;  ==  MyClass a(); */
        expect(p, TOK_P_SEMI, "';' after the declaration");
        return v;
    }

    if (check(p, TOK_P_ASSIGN))
    {
        const Token* eq = advance(p);

        if (ctx == VC_FIELD)
        {
            fail_at(p, eq, "fields cannot have initialisers; set '%s' in the constructor", v->name);
        }
        if (check(p, TOK_P_LBRACE))
        {
            PtrList list = { NULL, 0, 0 };

            if (!v->is_array)
            {
                fail_at(p, cur(p), "a '{ }' initialiser needs an array variable");
            }
            advance(p);
            if (!check(p, TOK_P_RBRACE))
            {
                do
                {
                    ptrlist_push(p->arena, &list, parse_expr(p));
                } while (match(p, TOK_P_COMMA) && !check(p, TOK_P_RBRACE));
            }
            expect(p, TOK_P_RBRACE, "'}' to end the initialiser");
            v->has_init_list = 1;
            v->init_list     = (Expr**)list.items;
            v->ninit         = list.count;
        }
        else
        {
            v->init = parse_expr(p);
        }
    }

    if (v->is_array && v->array_size == NULL && !v->has_init_list)
    {
        fail_at(p, name, "array '%s' needs a size or an initialiser", v->name);
    }
    expect(p, TOK_P_SEMI, "';' after the declaration");
    return v;
}

/* ======================================================================
   Statements
   ====================================================================== */

static Stmt* parse_statement(Parser* p);

static Stmt* parse_block(Parser* p)
{
    const Token* open = expect(p, TOK_P_LBRACE, "'{'");
    Stmt*        b    = new_stmt(p, ST_BLOCK, open);
    PtrList      list = { NULL, 0, 0 };

    while (!check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
    {
        int   start = p->pos;
        Stmt* s     = (Stmt*)guarded(p, guard_statement);

        if (s != NULL)
        {
            ptrlist_push(p->arena, &list, s);
        }
        else if (p->pos == start && !check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
        {
            advance(p);          /* guarantee progress */
        }
    }
    expect(p, TOK_P_RBRACE, "'}' to close the block");
    b->stmts  = (Stmt**)list.items;
    b->nstmts = list.count;
    return b;
}

static Stmt* parse_statement(Parser* p)
{
    const Token* t = cur(p);
    Stmt*        s;

    switch (t->kind)
    {
    case TOK_P_LBRACE:
        return parse_block(p);

    case TOK_P_SEMI:
        advance(p);
        return new_stmt(p, ST_EMPTY, t);

    case TOK_KW_IF:
        advance(p);
        s = new_stmt(p, ST_IF, t);
        expect(p, TOK_P_LPAREN, "'(' after 'if'");
        s->expr = parse_expr(p);
        expect(p, TOK_P_RPAREN, "')' after the condition");
        s->body = parse_statement(p);
        if (match(p, TOK_KW_ELSE))
        {
            s->else_body = parse_statement(p);
        }
        return s;

    case TOK_KW_WHILE:
        advance(p);
        s = new_stmt(p, ST_WHILE, t);
        expect(p, TOK_P_LPAREN, "'(' after 'while'");
        s->expr = parse_expr(p);
        expect(p, TOK_P_RPAREN, "')' after the condition");
        s->body = parse_statement(p);
        return s;

    case TOK_KW_DO:
        advance(p);
        s = new_stmt(p, ST_DO, t);
        s->body = parse_statement(p);
        expect(p, TOK_KW_WHILE, "'while' after the body of 'do'");
        expect(p, TOK_P_LPAREN, "'(' after 'while'");
        s->expr = parse_expr(p);
        expect(p, TOK_P_RPAREN, "')' after the condition");
        expect(p, TOK_P_SEMI, "';' after 'do ... while (...)'");
        return s;

    case TOK_KW_FOR:
        advance(p);
        s = new_stmt(p, ST_FOR, t);
        expect(p, TOK_P_LPAREN, "'(' after 'for'");

        if (check(p, TOK_P_SEMI))
        {
            advance(p);
        }
        else if (starts_type(p, 0))
        {
            Stmt* init = new_stmt(p, ST_VAR, cur(p));
            init->var  = parse_var_rest(p, parse_type(p), VC_LOCAL);   /* eats ';' */
            s->init    = init;
        }
        else
        {
            Stmt* init = new_stmt(p, ST_EXPR, cur(p));
            init->expr = parse_expr(p);
            expect(p, TOK_P_SEMI, "';' after the 'for' initialiser");
            s->init = init;
        }
        if (!check(p, TOK_P_SEMI))
        {
            s->expr = parse_expr(p);
        }
        expect(p, TOK_P_SEMI, "';' after the 'for' condition");
        if (!check(p, TOK_P_RPAREN))
        {
            s->step = parse_expr(p);
        }
        expect(p, TOK_P_RPAREN, "')' after the 'for' clauses");
        s->body = parse_statement(p);
        return s;

    case TOK_KW_SWITCH:
    {
        PtrList sections = { NULL, 0, 0 };

        advance(p);
        s = new_stmt(p, ST_SWITCH, t);
        expect(p, TOK_P_LPAREN, "'(' after 'switch'");
        s->expr = parse_expr(p);
        expect(p, TOK_P_RPAREN, "')' after the switch value");
        expect(p, TOK_P_LBRACE, "'{' to start the switch body");

        while (!check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
        {
            SwitchSection* sec;
            PtrList        labels = { NULL, 0, 0 };
            PtrList        body   = { NULL, 0, 0 };

            if (!check(p, TOK_KW_CASE) && !check(p, TOK_KW_DEFAULT))
            {
                fail_expected(p, "'case' or 'default'");
            }
            sec = (SwitchSection*)arena_alloc(p->arena, sizeof(SwitchSection));
            sec->line   = cur(p)->line;
            sec->column = cur(p)->column;

            /* one or more labels:  case 1: case 2: default: */
            while (check(p, TOK_KW_CASE) || check(p, TOK_KW_DEFAULT))
            {
                if (match(p, TOK_KW_DEFAULT))
                {
                    if (sec->has_default)
                    {
                        fail_at(p, cur(p), "'default' appears twice in the same group");
                    }
                    sec->has_default = 1;
                }
                else
                {
                    advance(p);
                    ptrlist_push(p->arena, &labels, parse_expr(p));
                }
                expect(p, TOK_P_COLON, "':' after the case label");
            }

            /* statements up to the next label or the closing brace */
            while (!check(p, TOK_KW_CASE) && !check(p, TOK_KW_DEFAULT) &&
                   !check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
            {
                int   start = p->pos;
                Stmt* st    = (Stmt*)guarded(p, guard_statement);

                if (st != NULL)
                {
                    ptrlist_push(p->arena, &body, st);
                }
                else if (p->pos == start && !check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
                {
                    advance(p);
                }
            }
            sec->labels  = (Expr**)labels.items;
            sec->nlabels = labels.count;
            sec->stmts   = (Stmt**)body.items;
            sec->nstmts  = body.count;
            ptrlist_push(p->arena, &sections, sec);
        }
        expect(p, TOK_P_RBRACE, "'}' to close the switch");
        s->sections  = (SwitchSection**)sections.items;
        s->nsections = sections.count;
        return s;
    }

    case TOK_KW_RETURN:
        advance(p);
        s = new_stmt(p, ST_RETURN, t);
        if (!check(p, TOK_P_SEMI))
        {
            s->expr = parse_expr(p);
        }
        expect(p, TOK_P_SEMI, "';' after 'return'");
        return s;

    case TOK_KW_BREAK:
        advance(p);
        s = new_stmt(p, ST_BREAK, t);
        expect(p, TOK_P_SEMI, "';' after 'break'");
        return s;

    case TOK_KW_CONTINUE:
        advance(p);
        s = new_stmt(p, ST_CONTINUE, t);
        expect(p, TOK_P_SEMI, "';' after 'continue'");
        return s;

    case TOK_KW_DELETE:
        advance(p);
        s = new_stmt(p, ST_DELETE, t);
        s->expr = parse_expr(p);
        expect(p, TOK_P_SEMI, "';' after 'delete'");
        return s;

    default:
        break;
    }

    /* 'critical { ... }': only a keyword before '{', so 'critical' is still usable as a name */
    if (is_word(t, "critical") && peek(p, 1)->kind == TOK_P_LBRACE)
    {
        advance(p);
        s = new_stmt(p, ST_CRITICAL, t);
        s->body = parse_block(p);
        return s;
    }

    if (starts_type(p, 0))
    {
        s = new_stmt(p, ST_VAR, t);
        s->var = parse_var_rest(p, parse_type(p), VC_LOCAL);
        return s;
    }

    /* 'Foo x' where Foo is not a class: say so instead of "expected ';'" */
    if (t->kind == TOK_IDENT && peek(p, 1)->kind == TOK_IDENT)
    {
        fail_at(p, t, "unknown type '%.*s'", (int)t->length, t->start);
    }

    s = new_stmt(p, ST_EXPR, t);
    s->expr = parse_expr(p);
    expect(p, TOK_P_SEMI, "';' after the expression");
    return s;
}

static void* guard_statement(Parser* p)
{
    return parse_statement(p);
}

/* ======================================================================
   Functions, classes, top level
   ====================================================================== */

/* '(' [params] ')'  -  extern declarations may omit names and end in '...' */
static void parse_params(Parser* p, FuncDecl* f, int is_extern)
{
    PtrList list = { NULL, 0, 0 };

    expect(p, TOK_P_LPAREN, "'('");
    if (!check(p, TOK_P_RPAREN))
    {
        do
        {
            Param* pr;

            if (check(p, TOK_P_ELLIPSIS))
            {
                if (!is_extern)
                {
                    fail_at(p, cur(p), "'...' is only allowed in extern declarations");
                }
                advance(p);
                f->variadic = 1;
                break;
            }
            pr = (Param*)arena_alloc(p->arena, sizeof(Param));
            pr->line   = cur(p)->line;
            pr->column = cur(p)->column;
            pr->type   = parse_type(p);
            if (check(p, TOK_IDENT))
            {
                pr->name = copy_token_text(p, advance(p));
            }
            else if (!is_extern)
            {
                fail_expected(p, "a parameter name");
            }
            parse_array_suffix(p, &pr->is_array, &pr->array_size);
            ptrlist_push(p->arena, &list, pr);
        } while (match(p, TOK_P_COMMA));
    }
    expect(p, TOK_P_RPAREN, "')' after the parameters");
    f->params  = (Param**)list.items;
    f->nparams = list.count;
}

static FuncDecl* new_func(Parser* p, FuncKind kind, const Token* at)
{
    FuncDecl* f = (FuncDecl*)arena_alloc(p->arena, sizeof(FuncDecl));
    f->kind   = kind;
    f->line   = at->line;
    f->column = at->column;
    return f;
}

/* One class member; returns a Member*. */
static void* guard_member(Parser* p)
{
    Member*      m       = (Member*)arena_alloc(p->arena, sizeof(Member));
    Access       access  = ACC_PUBLIC;       /* class members are public unless marked 'private' */
    int          has_acc = 0;
    const Token* t;

    if (check(p, TOK_KW_PUBLIC))
    {
        fail_at(p, cur(p), "there is no 'public' in Mica: everything is public unless you write 'private'");
    }
    if (check(p, TOK_KW_PRIVATE))
    {
        access  = ACC_PRIVATE;
        has_acc = 1;
        advance(p);
    }
    t = cur(p);

    if (is_word(t, "interrupt") && starts_type(p, 1))
    {
        fail_at(p, t, "an interrupt handler must be a function outside any class, not a method "
                      "(the hardware has no object to call it on)");
    }

    if (t->kind == TOK_P_TILDE)
    {
        const Token* name;
        FuncDecl*    f;

        advance(p);
        name = cur(p);
        if (name->kind != TOK_IDENT || strlen(p->cur_class) != name->length ||
            memcmp(name->start, p->cur_class, name->length) != 0)
        {
            fail_at(p, name, "a destructor must be named '~%s'", p->cur_class);
        }
        advance(p);
        f = new_func(p, FK_DTOR, t);
        f->access = access;
        f->access_explicit = has_acc;
        f->name   = copy_token_text(p, name);
        expect(p, TOK_P_LPAREN, "'('");
        expect(p, TOK_P_RPAREN, "')' (a destructor takes no parameters)");
        f->body = parse_block(p);
        m->kind = MEM_FUNC;
        m->func = f;
        return m;
    }

    if (t->kind == TOK_IDENT && strlen(p->cur_class) == t->length &&
        memcmp(t->start, p->cur_class, t->length) == 0 && peek(p, 1)->kind == TOK_P_LPAREN)
    {
        FuncDecl* f = new_func(p, FK_CTOR, t);
        advance(p);
        f->access = access;
        f->access_explicit = has_acc;
        f->name   = copy_token_text(p, t);
        parse_params(p, f, 0);
        f->body = parse_block(p);
        m->kind = MEM_FUNC;
        m->func = f;
        return m;
    }

    {
        TypeRef*     type = parse_type(p);
        const Token* name = cur(p);

        if (name->kind == TOK_IDENT && peek(p, 1)->kind == TOK_P_LPAREN)
        {
            FuncDecl* f = new_func(p, FK_METHOD, name);
            advance(p);
            f->access = access;
            f->access_explicit = has_acc;
            f->ret    = type;
            f->name   = copy_token_text(p, name);
            parse_params(p, f, 0);
            f->body = parse_block(p);
            m->kind = MEM_FUNC;
            m->func = f;
            return m;
        }

        m->kind  = MEM_FIELD;
        m->field = parse_var_rest(p, type, VC_FIELD);
        m->field->access = access;
        m->field->access_explicit = has_acc;
        return m;
    }
}

static ClassDecl* parse_class(Parser* p, Access access, int has_acc)
{
    const Token* kw   = expect(p, TOK_KW_CLASS, "'class'");
    const Token* name = expect(p, TOK_IDENT, "a class name");
    ClassDecl*   c    = (ClassDecl*)arena_alloc(p->arena, sizeof(ClassDecl));
    PtrList      list = { NULL, 0, 0 };

    c->access          = access;
    c->access_explicit = has_acc;
    c->name            = copy_token_text(p, name);
    c->line            = kw->line;
    c->column          = kw->column;

    expect(p, TOK_P_LBRACE, "'{' after the class name");
    p->cur_class = c->name;
    while (!check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
    {
        int     start = p->pos;
        Member* m     = (Member*)guarded(p, guard_member);

        if (m != NULL)
        {
            ptrlist_push(p->arena, &list, m);
        }
        else if (p->pos == start && !check(p, TOK_P_RBRACE) && !check(p, TOK_EOF))
        {
            advance(p);
        }
    }
    p->cur_class = NULL;
    expect(p, TOK_P_RBRACE, "'}' to close the class");
    c->members  = (Member**)list.items;
    c->nmembers = list.count;
    return c;
}

/* extern ["header.h"] type name(params); */
static FuncDecl* parse_extern(Parser* p)
{
    const Token* kw = expect(p, TOK_KW_EXTERN, "'extern'");
    FuncDecl*    f  = new_func(p, FK_EXTERN, kw);
    const Token* name;

    if (check(p, TOK_STRING_LITERAL))
    {
        const Token* h = advance(p);
        f->header = arena_strndup(p->arena, h->start + 1, h->length - 2);
    }
    f->ret  = parse_type(p);
    name    = expect(p, TOK_IDENT, "a function name");
    f->name = copy_token_text(p, name);
    parse_params(p, f, 1);
    /* optional:  stack 512   (bytes of stack the C function uses; only a keyword here) */
    if (is_word(cur(p), "stack"))
    {
        const Token* n;
        advance(p);
        n = cur(p);
        if (n->kind != TOK_INT_LITERAL)
        {
            fail_expected(p, "the number of stack bytes after 'stack'");
        }
        advance(p);
        f->has_stack   = 1;
        f->stack_bytes = strtol(copy_token_text(p, n), NULL, 0);
    }
    expect(p, TOK_P_SEMI, "';' after the extern declaration");
    return f;
}

/* At 'name (' : is this  'Class name(args);'  (an object) rather than a
   function definition?  True when the matching ')' is followed by ';'. */
static int object_declaration_ahead(const Parser* p)
{
    int n     = 2;              /* token 0 = name, token 1 = '(' */
    int depth = 1;

    while (depth > 0)
    {
        TokenKind k = peek(p, n)->kind;
        if (k == TOK_EOF)
        {
            return 0;
        }
        if (k == TOK_P_LPAREN)
        {
            depth++;
        }
        else if (k == TOK_P_RPAREN)
        {
            depth--;
        }
        n++;
    }
    return peek(p, n)->kind == TOK_P_SEMI;
}

static void* guard_top_item(Parser* p)
{
    TopItem*     item    = (TopItem*)arena_alloc(p->arena, sizeof(TopItem));
    Access       access  = ACC_PUBLIC;       /* everything is public unless marked 'private' */
    int          has_acc = 0;
    int          is_isr  = 0;

    if (check(p, TOK_KW_EXTERN))
    {
        item->kind = TOP_FUNC;
        item->func = parse_extern(p);
        return item;
    }

    if (check(p, TOK_KW_PUBLIC))
    {
        fail_at(p, cur(p), "there is no 'public' in Mica: everything is public unless you write 'private'");
    }
    if (check(p, TOK_KW_PRIVATE))
    {
        access  = ACC_PRIVATE;
        has_acc = 1;
        advance(p);
    }

    /* 'interrupt' is only a keyword here (before a type), so it can still be used as a name */
    if (is_word(cur(p), "interrupt") && starts_type(p, 1))
    {
        advance(p);
        is_isr = 1;
    }

    if (check(p, TOK_KW_CLASS))
    {
        item->kind = TOP_CLASS;
        item->cls  = parse_class(p, access, has_acc);
        return item;
    }

    {
        TypeRef*     type = parse_type(p);
        const Token* name = cur(p);

        if (name->kind == TOK_IDENT && peek(p, 1)->kind == TOK_P_LPAREN &&
            !(type->base == BT_CLASS && type->pointers == 0 && object_declaration_ahead(p)))
        {
            FuncDecl* f = new_func(p, FK_FUNCTION, name);
            advance(p);
            f->access = access;
            f->access_explicit = has_acc;
            f->ret    = type;
            f->name   = copy_token_text(p, name);
            parse_params(p, f, 0);
            f->body   = parse_block(p);
            f->is_interrupt = is_isr;
            item->kind = TOP_FUNC;
            item->func = f;
            return item;
        }

        if (is_isr)
        {
            fail_at(p, name, "only a function can be an interrupt handler");
        }
        item->kind = TOP_VAR;
        item->var  = parse_var_rest(p, type, VC_GLOBAL);
        item->var->access = access;
        item->var->access_explicit = has_acc;
        return item;
    }
}

Unit* parse_unit(Session* s, const char* source, const char* filename)
{
    Parser  p;
    Unit*   unit = (Unit*)arena_alloc(&s->arena, sizeof(Unit));
    PtrList list = { NULL, 0, 0 };
    jmp_buf top;

    memset(&p, 0, sizeof p);
    p.sess     = s;
    p.arena    = &s->arena;
    p.filename = arena_strndup(&s->arena, filename, strlen(filename));
    p.toks     = lex_all(source, filename, 1, &p.count, &s->error_count);
    p.pos      = 0;
    p.recover  = &top;

    unit->filename = p.filename;

    /* An error outside any guarded region (should not happen) lands here. */
    if (setjmp(top) != 0)
    {
        synchronize(&p);
    }

    while (!check(&p, TOK_EOF))
    {
        int       start = p.pos;
        TopItem*  item  = (TopItem*)guarded(&p, guard_top_item);

        if (item != NULL)
        {
            ptrlist_push(&s->arena, &list, item);
        }
        else if (p.pos == start && !check(&p, TOK_EOF))
        {
            advance(&p);
        }
    }

    unit->items  = (TopItem**)list.items;
    unit->nitems = list.count;
    free(p.toks);
    return unit;
}
