/* sema.c - semantic checks. See sema.h and DESIGN.md. */
#include "sema.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================
   Tables and state
   ====================================================================== */

typedef struct ClassInfo
{
    ClassDecl* decl;
    Unit*      unit;
    int        state;      /* cycle detection: 0 new, 1 visiting, 2 done */
} ClassInfo;

typedef struct GlobalSym
{
    const char* name;
    VarDecl*    var;
    FuncDecl*   func;
    Unit*       unit;
} GlobalSym;

typedef struct LocalSym
{
    const char* name;
    VarDecl*    var;
    Param*      param;
} LocalSym;

typedef enum VarContext { VC_LOCAL, VC_GLOBAL, VC_FIELD } VarContext;

typedef struct Sema
{
    Session*   sess;
    Arena*     arena;
    const MicaConfig* cfg;
    PtrList    classes;     /* ClassInfo* */
    PtrList    globals;     /* GlobalSym* */

    Unit*      unit;        /* file being checked (for messages and access) */
    ClassDecl* cls;         /* class whose code is being checked, or NULL */
    FuncDecl*  func;
    TypeRef*   ret;         /* return type of the current function */
    int        loop_depth;
    int        switch_depth;

    LocalSym*  locals;
    int        nlocals, caplocals;
    int*       marks;
    int        nmarks, capmarks;
} Sema;

static void errorf(Sema* S, int line, int col, const char* fmt, ...)
{
    va_list ap;
    char    msg[600];

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s(%d,%d): error: %s\n", S->unit != NULL ? S->unit->filename : "?",
            line, col, msg);
    S->sess->error_count++;
}

/* ======================================================================
   Types
   ====================================================================== */

/* fields in order: base, class_name, is_const, is_volatile, pointers, line, column, is_array_value */
#define STATIC_TYPE(name, b, c, p) static TypeRef name = { b, NULL, c, 0, p, 0, 0, 0 }
STATIC_TYPE(T_VOID,   BT_VOID,   0, 0);
STATIC_TYPE(T_BOOL,   BT_BOOL,   0, 0);
STATIC_TYPE(T_FLOAT,  BT_FLOAT,  0, 0);
STATIC_TYPE(T_INT8,   BT_INT8,   0, 0);
STATIC_TYPE(T_UINT8,  BT_UINT8,  0, 0);
STATIC_TYPE(T_INT16,  BT_INT16,  0, 0);
STATIC_TYPE(T_UINT16, BT_UINT16, 0, 0);
STATIC_TYPE(T_INT32,  BT_INT32,  0, 0);
STATIC_TYPE(T_UINT32, BT_UINT32, 0, 0);
STATIC_TYPE(T_INT64,  BT_INT64,  0, 0);
STATIC_TYPE(T_UINT64, BT_UINT64, 0, 0);
STATIC_TYPE(T_NULL,   BT_NULL,   0, 0);
STATIC_TYPE(T_FUNC,   BT_FUNC,   0, 0);
STATIC_TYPE(T_CSTR,   BT_CHAR,   1, 1);      /* const char*  (string literals) */

static const char* const kTypeNames[] =
{
    "void", "bool", "float", "char", "int", "int8", "uint8", "int16", "uint16",
    "int32", "uint32", "int64", "uint64"
};

/* 'char' is uint8 and 'int' is int32 */
static BaseKind canon(BaseKind b)
{
    if (b == BT_INT)  { return BT_INT32; }
    if (b == BT_CHAR) { return BT_UINT8; }
    return b;
}

static int is_int_base(BaseKind b) { return b >= BT_CHAR && b <= BT_UINT64; }

static int is_intT(const TypeRef* t)   { return t->pointers == 0 && is_int_base(t->base); }
static int is_floatT(const TypeRef* t) { return t->pointers == 0 && t->base == BT_FLOAT; }
static int is_boolT(const TypeRef* t)  { return t->pointers == 0 && t->base == BT_BOOL; }
static int is_numT(const TypeRef* t)   { return is_intT(t) || is_floatT(t); }
static int is_ptrT(const TypeRef* t)   { return t->pointers > 0; }
static int is_classval(const TypeRef* t) { return t->base == BT_CLASS && t->pointers == 0; }
static int is_voidval(const TypeRef* t)  { return t->base == BT_VOID && t->pointers == 0; }
static int is_scalarT(const TypeRef* t)
{
    return is_numT(t) || is_boolT(t) || is_ptrT(t) || t->base == BT_NULL;
}

static int bits_of(BaseKind b)
{
    switch (canon(b))
    {
    case BT_INT8: case BT_UINT8:   return 8;
    case BT_INT16: case BT_UINT16: return 16;
    case BT_INT32: case BT_UINT32: return 32;
    default:                       return 64;
    }
}

static int signed_of(BaseKind b)
{
    switch (canon(b))
    {
    case BT_INT8: case BT_INT16: case BT_INT32: case BT_INT64: return 1;
    default:                                                    return 0;
    }
}

static int const_fits(long long v, BaseKind b)
{
    int bits = bits_of(b);
    if (signed_of(b))
    {
        long long lim;
        if (bits == 64)
        {
            return 1;
        }
        lim = 1LL << (bits - 1);
        return v >= -lim && v < lim;
    }
    if (v < 0)
    {
        return 0;
    }
    if (bits == 64)
    {
        return 1;
    }
    return v < (1LL << bits);
}

static TypeRef* int_type(BaseKind b)
{
    switch (canon(b))
    {
    case BT_INT8:   return &T_INT8;
    case BT_UINT8:  return &T_UINT8;
    case BT_INT16:  return &T_INT16;
    case BT_UINT16: return &T_UINT16;
    case BT_INT32:  return &T_INT32;
    case BT_UINT32: return &T_UINT32;
    case BT_INT64:  return &T_INT64;
    default:        return &T_UINT64;
    }
}

/* integer promotion: anything narrower than 32 bits becomes int32 */
static TypeRef* promote(const TypeRef* t)
{
    if (t->base == BT_FLOAT)
    {
        return &T_FLOAT;
    }
    if (bits_of(t->base) < 32)
    {
        return &T_INT32;
    }
    return int_type(t->base);
}

static int same_pointee(const TypeRef* a, const TypeRef* b)
{
    if (canon(a->base) != canon(b->base) || a->pointers != b->pointers)
    {
        return 0;
    }
    if (a->base == BT_CLASS && strcmp(a->class_name, b->class_name) != 0)
    {
        return 0;
    }
    return 1;
}

static int type_equal(const TypeRef* a, const TypeRef* b)
{
    if (!same_pointee(a, b))
    {
        return 0;
    }
    return a->pointers == 0 || (a->is_const == b->is_const && a->is_volatile == b->is_volatile);
}

static const char* tstr(const TypeRef* t)
{
    static char bufs[4][96];
    static int  next = 0;
    char*       b = bufs[next++ & 3];
    const char* name;
    int         n, i;

    if (t == NULL)
    {
        return "?";
    }
    if (t->base == BT_CLASS)     { name = t->class_name; }
    else if (t->base == BT_NULL) { name = "null"; }
    else if (t->base == BT_FUNC) { name = "function"; }
    else                         { name = kTypeNames[t->base]; }

    n = snprintf(b, 96, "%s%s%s", t->is_const ? "const " : "", t->is_volatile ? "volatile " : "", name);
    if (n > 88)
    {
        n = 88;
    }
    for (i = 0; i < t->pointers && n < 94; i++)
    {
        b[n++] = '*';
    }
    b[n] = '\0';
    return b;
}

static TypeRef* clone_type(Sema* S, const TypeRef* t)
{
    TypeRef* c = (TypeRef*)arena_alloc(S->arena, sizeof(TypeRef));
    *c = *t;
    return c;
}

static TypeRef* make_class_ptr(Sema* S, const char* name, int pointers)
{
    TypeRef* t = (TypeRef*)arena_alloc(S->arena, sizeof(TypeRef));
    t->base       = BT_CLASS;
    t->class_name = name;
    t->pointers   = pointers;
    return t;
}

/* ======================================================================
   Symbol tables
   ====================================================================== */

static ClassInfo* find_class(Sema* S, const char* name)
{
    int i;
    for (i = 0; i < S->classes.count; i++)
    {
        ClassInfo* ci = (ClassInfo*)S->classes.items[i];
        if (strcmp(ci->decl->name, name) == 0)
        {
            return ci;
        }
    }
    return NULL;
}

static GlobalSym* find_global(Sema* S, const char* name)
{
    int i;
    for (i = 0; i < S->globals.count; i++)
    {
        GlobalSym* g = (GlobalSym*)S->globals.items[i];
        if (strcmp(g->name, name) == 0)
        {
            return g;
        }
    }
    return NULL;
}

static VarDecl* find_field(const ClassDecl* c, const char* name)
{
    int i;
    for (i = 0; i < c->nmembers; i++)
    {
        const Member* m = c->members[i];
        if (m->kind == MEM_FIELD && strcmp(m->field->name, name) == 0)
        {
            return m->field;
        }
    }
    return NULL;
}

static FuncDecl* find_method(const ClassDecl* c, const char* name)
{
    int i;
    for (i = 0; i < c->nmembers; i++)
    {
        const Member* m = c->members[i];
        if (m->kind == MEM_FUNC && m->func->kind == FK_METHOD && strcmp(m->func->name, name) == 0)
        {
            return m->func;
        }
    }
    return NULL;
}

static void push_scope(Sema* S)
{
    if (S->nmarks == S->capmarks)
    {
        S->capmarks = S->capmarks == 0 ? 16 : S->capmarks * 2;
        S->marks    = (int*)realloc(S->marks, (size_t)S->capmarks * sizeof(int));
        if (S->marks == NULL) { fprintf(stderr, "mica: fatal: out of memory\n"); exit(3); }
    }
    S->marks[S->nmarks++] = S->nlocals;
}

static void pop_scope(Sema* S)
{
    S->nlocals = S->marks[--S->nmarks];
}

static LocalSym* find_local(Sema* S, const char* name)
{
    int i;
    for (i = S->nlocals - 1; i >= 0; i--)
    {
        if (strcmp(S->locals[i].name, name) == 0)
        {
            return &S->locals[i];
        }
    }
    return NULL;
}

/* Names that are fine in Mica but would break the generated C. */
static void check_c_name(Sema* S, const char* name, int line, int col)
{
    static const char* const kReserved[] =
    {
        "auto", "double", "enum", "goto", "long", "register", "restrict", "short", "signed",
        "static", "struct", "typedef", "union", "unsigned", "volatile", "inline",
        "self", "NULL", "M_ALLOC", "M_FREE"
    };
    size_t i;

    for (i = 0; i < sizeof(kReserved) / sizeof(kReserved[0]); i++)
    {
        if (strcmp(name, kReserved[i]) == 0)
        {
            errorf(S, line, col, "'%s' cannot be used as a name: it is reserved by the C code Mica generates", name);
            return;
        }
    }
    if (strncmp(name, "mica_", 5) == 0)
    {
        errorf(S, line, col, "names starting with 'mica_' are reserved for generated code ('%s')", name);
    }
}

/* A register placed with 'at' becomes a C macro with the same name, so no local variable,
   parameter or field may use that name (the macro would rewrite it). */
static void check_placed_clash(Sema* S, const char* name, int line, int col)
{
    GlobalSym* g = find_global(S, name);
    if (g != NULL && g->var != NULL && g->var->at_address != NULL)
    {
        errorf(S, line, col, "'%s' is placed at a fixed address (the generated C defines it as a macro), "
                             "so the name cannot be reused for a local variable, parameter or field", name);
    }
}

static void add_local(Sema* S, const char* name, VarDecl* v, Param* p, int line, int col)
{
    int start = S->nmarks > 0 ? S->marks[S->nmarks - 1] : 0;
    int i;

    check_c_name(S, name, line, col);
    check_placed_clash(S, name, line, col);

    for (i = S->nlocals - 1; i >= start; i--)
    {
        if (strcmp(S->locals[i].name, name) == 0)
        {
            errorf(S, line, col, "'%s' is already declared in this scope", name);
            return;
        }
    }
    if (S->nlocals == S->caplocals)
    {
        S->caplocals = S->caplocals == 0 ? 64 : S->caplocals * 2;
        S->locals    = (LocalSym*)realloc(S->locals, (size_t)S->caplocals * sizeof(LocalSym));
        if (S->locals == NULL) { fprintf(stderr, "mica: fatal: out of memory\n"); exit(3); }
    }
    S->locals[S->nlocals].name  = name;
    S->locals[S->nlocals].var   = v;
    S->locals[S->nlocals].param = p;
    S->nlocals++;
}

/* ---- access ------------------------------------------------------------ */

static int class_visible(const Sema* S, const ClassInfo* ci)
{
    return ci->decl->access == ACC_PUBLIC || ci->unit == S->unit;
}

static void check_type_ref(Sema* S, const TypeRef* t)
{
    if (t->base == BT_CLASS)
    {
        ClassInfo* ci = find_class(S, t->class_name);
        if (ci != NULL && !class_visible(S, ci))
        {
            errorf(S, t->line, t->column,
                   "class '%s' is marked 'private', so it can only be used inside %s",
                   t->class_name, ci->unit->filename);
        }
    }
}

static void check_member_access(Sema* S, ClassDecl* owner, Access a, const char* name,
                                int line, int col)
{
    if (a == ACC_PRIVATE && S->cls != owner)
    {
        errorf(S, line, col, "'%s' is marked 'private', so it can only be used inside class '%s'",
               name, owner->name);
    }
}

static void check_global_access(Sema* S, const GlobalSym* g, Access a, const char* name,
                                int line, int col)
{
    if (a == ACC_PRIVATE && g->unit != S->unit)
    {
        errorf(S, line, col, "'%s' is marked 'private', so it can only be used inside %s",
               name, g->unit->filename);
    }
}

static TypeRef* param_type(Sema* S, const Param* pr)
{
    TypeRef* t;
    if (!pr->is_array)
    {
        return pr->type;
    }
    t = clone_type(S, pr->type);
    t->pointers++;
    return t;
}

/* ======================================================================
   Literals and constants
   ====================================================================== */

static int parse_int_literal(const char* text, unsigned long long* out)
{
    const char*        p = text;
    unsigned           base = 10;
    unsigned long long v = 0;

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))      { base = 16; p += 2; }
    else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) { base = 2;  p += 2; }

    for (; *p != '\0'; p++)
    {
        unsigned d;
        if (*p >= '0' && *p <= '9')      { d = (unsigned)(*p - '0'); }
        else if (*p >= 'a' && *p <= 'f') { d = (unsigned)(*p - 'a') + 10u; }
        else                             { d = (unsigned)(*p - 'A') + 10u; }
        if (v > (ULLONG_MAX - d) / base)
        {
            return 1;      /* overflow */
        }
        v = v * base + d;
    }
    *out = v;
    return 0;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    return c - 'A' + 10;
}

static long long parse_char_literal(const char* text)
{
    if (text[1] == '\\')
    {
        switch (text[2])
        {
        case 'n':  return 10;
        case 'r':  return 13;
        case 't':  return 9;
        case '0':  return 0;
        case 'x':  return hex_value(text[3]) * 16 + hex_value(text[4]);
        default:   return (unsigned char)text[2];     /* \\ \' \" */
        }
    }
    return (unsigned char)text[1];
}

/* Can this expression be evaluated at compile time? (global initialisers) */
static int is_const_expr(const Expr* e)
{
    switch (e->kind)
    {
    case EX_INT: case EX_FLOAT: case EX_CHAR: case EX_STRING:
    case EX_BOOL: case EX_NULL: case EX_SIZEOF:
        return 1;
    case EX_UNARY:
        return (e->op == TOK_P_PLUS || e->op == TOK_P_MINUS || e->op == TOK_P_TILDE ||
                e->op == TOK_P_NOT) && is_const_expr(e->a);
    case EX_BINARY:
        return is_const_expr(e->a) && is_const_expr(e->b);
    case EX_COND:
        return is_const_expr(e->a) && is_const_expr(e->b) && is_const_expr(e->c);
    case EX_CAST:
        return is_const_expr(e->a);
    default:
        return 0;
    }
}

/* ======================================================================
   Conversions
   ====================================================================== */

static void set_hint(char* hint, size_t size, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(hint, size, fmt, ap);
    va_end(ap);
}

/* Pointer 'from' to pointer 'to', implicitly. */
static int pointer_ok(const TypeRef* to, const TypeRef* from, char* hint, size_t hs)
{
    if (from->is_volatile && !to->is_volatile)
    {
        set_hint(hint, hs, "this would discard 'volatile' (the C compiler could then cache register accesses)");
        return 0;
    }
    if (to->base == BT_VOID && to->pointers == 1)
    {
        if (from->is_const && !to->is_const)
        {
            set_hint(hint, hs, "this would discard 'const'");
            return 0;
        }
        return 1;
    }
    if (from->base == BT_VOID && from->pointers == 1)
    {
        set_hint(hint, hs, "'void*' needs an explicit cast to '%s'", tstr(to));
        return 0;
    }
    if (!same_pointee(to, from))
    {
        set_hint(hint, hs, "the pointer types are not compatible");
        return 0;
    }
    if (from->is_const && !to->is_const)
    {
        set_hint(hint, hs, "this would discard 'const'");
        return 0;
    }
    return 1;
}

/* sizeof(...) and arithmetic made only of sizeof and constants: a size is
   never negative, so it may go into any integer of 32 bits or more
   (e.g. 'int n = sizeof(Vec);'). */
static int is_size_expr(const Expr* e, int* has_sizeof)
{
    switch (e->kind)
    {
    case EX_SIZEOF:
        *has_sizeof = 1;
        return 1;
    case EX_INT:
        return e->has_const && e->const_value >= 0;
    case EX_BINARY:
        if (e->op == TOK_P_PLUS || e->op == TOK_P_STAR || e->op == TOK_P_SLASH ||
            e->op == TOK_P_PERCENT || e->op == TOK_P_SHL || e->op == TOK_P_SHR)
        {
            return is_size_expr(e->a, has_sizeof) && is_size_expr(e->b, has_sizeof);
        }
        return 0;
    default:
        return 0;
    }
}

/* Can 'from' be used where a 'to' is expected, with no cast? */
static int implicit_ok(const TypeRef* to, const Expr* from, char* hint, size_t hs)
{
    const TypeRef* ft = from->sem_type;

    hint[0] = '\0';
    if (is_voidval(ft))
    {
        set_hint(hint, hs, "the expression returns nothing (void)");
        return 0;
    }
    if (ft->base == BT_NULL)
    {
        if (to->pointers > 0)
        {
            return 1;
        }
        set_hint(hint, hs, "'null' can only be used with pointers");
        return 0;
    }
    if (to->pointers > 0)
    {
        if (ft->pointers == 0)
        {
            set_hint(hint, hs, "a pointer is required here");
            return 0;
        }
        return pointer_ok(to, ft, hint, hs);
    }
    if (is_classval(to) || is_classval(ft))
    {
        set_hint(hint, hs, "objects are never copied; use a pointer");
        return 0;
    }
    if (ft->pointers > 0)
    {
        set_hint(hint, hs, "a pointer cannot be used as a number");
        return 0;
    }
    if (is_boolT(to))
    {
        if (is_boolT(ft))
        {
            return 1;
        }
        set_hint(hint, hs, "bool and numbers are not interchangeable; compare explicitly (x != 0) or cast");
        return 0;
    }
    if (is_floatT(to))
    {
        if (is_floatT(ft) || is_intT(ft))
        {
            return 1;
        }
        set_hint(hint, hs, "bool and numbers are not interchangeable");
        return 0;
    }
    if (is_intT(to))
    {
        BaseKind fb, tb;
        if (is_floatT(ft))
        {
            set_hint(hint, hs, "the fraction would be lost; write a cast: (%s)expr", tstr(to));
            return 0;
        }
        if (is_boolT(ft))
        {
            set_hint(hint, hs, "bool and numbers are not interchangeable; use a cast");
            return 0;
        }
        if (from->has_const && const_fits(from->const_value, to->base))
        {
            return 1;
        }
        {
            int has_sizeof = 0;
            if (is_size_expr(from, &has_sizeof) && has_sizeof && bits_of(to->base) >= 32)
            {
                return 1;
            }
        }
        if (from->has_const)
        {
            set_hint(hint, hs, "the value %lld does not fit in '%s'; write a cast if you want it truncated: (%s)expr",
                     from->const_value, tstr(to), tstr(to));
            return 0;
        }
        fb = canon(ft->base);
        tb = canon(to->base);
        if (signed_of(fb) == signed_of(tb) && bits_of(fb) <= bits_of(tb))
        {
            return 1;
        }
        if (!signed_of(fb) && signed_of(tb) && bits_of(fb) < bits_of(tb))
        {
            return 1;
        }
        if (signed_of(fb) != signed_of(tb))
        {
            set_hint(hint, hs, "the sign could change the value; write a cast: (%s)expr", tstr(to));
        }
        else
        {
            set_hint(hint, hs, "it may lose data; write a cast: (%s)expr", tstr(to));
        }
        return 0;
    }
    set_hint(hint, hs, "the types are not compatible");
    return 0;
}

static int convert_check(Sema* S, const TypeRef* to, Expr* from, const char* ctx)
{
    char hint[200];

    if (to == NULL || from->sem_type == NULL)
    {
        return 0;                 /* an error was already reported */
    }
    if (implicit_ok(to, from, hint, sizeof hint))
    {
        return 1;
    }
    errorf(S, from->line, from->column, "cannot convert '%s' to '%s' in %s%s%s",
           tstr(from->sem_type), tstr(to), ctx, hint[0] != '\0' ? ": " : "", hint);
    return 0;
}

/* An explicit cast (T)expr. */
static int explicit_ok(const TypeRef* to, const TypeRef* from, char* hint, size_t hs)
{
    hint[0] = '\0';
    if (is_voidval(to))
    {
        set_hint(hint, hs, "cannot cast to void");
        return 0;
    }
    if (is_voidval(from))
    {
        set_hint(hint, hs, "the expression returns nothing (void)");
        return 0;
    }
    if (is_classval(to) || is_classval(from))
    {
        set_hint(hint, hs, "objects cannot be cast");
        return 0;
    }
    if (from->base == BT_NULL)
    {
        if (to->pointers > 0)
        {
            return 1;
        }
        set_hint(hint, hs, "'null' can only be used with pointers");
        return 0;
    }
    if (to->pointers == 0 && from->pointers == 0)
    {
        if ((is_numT(to) || is_boolT(to)) && (is_numT(from) || is_boolT(from)))
        {
            return 1;
        }
        set_hint(hint, hs, "invalid cast");
        return 0;
    }
    if (to->pointers > 0 && from->pointers > 0)
    {
        if (from->is_const && !to->is_const)
        {
            set_hint(hint, hs, "a cast must not remove 'const'");
            return 0;
        }
        if (from->is_volatile && !to->is_volatile)
        {
            set_hint(hint, hs, "a cast must not remove 'volatile'");
            return 0;
        }
        if ((to->base == BT_VOID && to->pointers == 1) ||
            (from->base == BT_VOID && from->pointers == 1) || same_pointee(to, from))
        {
            return 1;
        }
        set_hint(hint, hs, "casting between unrelated pointer types is not allowed; "
                           "go through 'void*' if you really mean it");
        return 0;
    }
    set_hint(hint, hs, "casts between pointers and numbers are only allowed for a constant address "
                       "such as (volatile uint32*)0x40020014");
    return 0;
}

/* ======================================================================
   Expressions
   ====================================================================== */

static TypeRef* check_expr_any(Sema* S, Expr* e);
static TypeRef* check_expr(Sema* S, Expr* e);
static TypeRef* check_value(Sema* S, Expr* e);
static void     check_var_decl(Sema* S, VarDecl* v, VarContext ctx);

static TypeRef* var_value_type(Sema* S, VarDecl* v, Expr* e)
{
    if (v->is_array)
    {
        TypeRef* t = clone_type(S, v->type);
        t->pointers++;
        t->is_array_value = 1;
        e->is_lvalue = 0;
        return t;
    }
    e->is_lvalue = 1;
    return v->type;
}

static TypeRef* check_ident(Sema* S, Expr* e)
{
    LocalSym* ls = find_local(S, e->text);
    GlobalSym* g;

    if (ls != NULL)
    {
        if (ls->var != NULL)
        {
            e->sym = SYM_LOCAL;
            e->var = ls->var;
            return var_value_type(S, ls->var, e);
        }
        e->sym      = SYM_PARAM;
        e->param    = ls->param;
        e->is_lvalue = 1;
        return param_type(S, ls->param);
    }

    if (S->cls != NULL)
    {
        VarDecl*  f = find_field(S->cls, e->text);
        FuncDecl* m;
        if (f != NULL)
        {
            e->sym = SYM_FIELD;
            e->var = f;
            e->owner = S->cls;
            e->implicit_this = 1;
            return var_value_type(S, f, e);
        }
        m = find_method(S->cls, e->text);
        if (m != NULL)
        {
            e->sym = SYM_METHOD;
            e->func = m;
            e->owner = S->cls;
            e->implicit_this = 1;
            return &T_FUNC;
        }
    }

    g = find_global(S, e->text);
    if (g != NULL)
    {
        if (g->var != NULL)
        {
            check_global_access(S, g, g->var->access, e->text, e->line, e->column);
            e->sym = SYM_GLOBAL;
            e->var = g->var;
            if (S->cls != NULL) { g->var->cg_export = 1; }   /* class code is its own C file */
            return var_value_type(S, g->var, e);
        }
        if (g->func->kind != FK_EXTERN)       /* extern C functions are visible everywhere */
        {
            check_global_access(S, g, g->func->access, e->text, e->line, e->column);
        }
        e->sym  = SYM_FUNC;
        e->func = g->func;
        if (S->cls != NULL) { g->func->cg_export = 1; }
        return &T_FUNC;
    }

    if (find_class(S, e->text) != NULL)
    {
        errorf(S, e->line, e->column,
               "'%s' is a class, not a value; declare an object with '%s name();'", e->text, e->text);
    }
    else
    {
        errorf(S, e->line, e->column, "unknown name '%s'", e->text);
    }
    return NULL;
}

/* Result type of arithmetic between two numeric operands (C rules, but a
   signed/unsigned mix is an error). NULL if there is an error. */
static TypeRef* arith_result(Sema* S, Expr* l, Expr* r, const char* op, int line, int col)
{
    const TypeRef* lt = l->sem_type;
    const TypeRef* rt = r->sem_type;
    const TypeRef* s;
    const TypeRef* u;

    if (is_floatT(lt) || is_floatT(rt))
    {
        return &T_FLOAT;
    }
    lt = promote(lt);
    rt = promote(rt);
    if (canon(lt->base) == canon(rt->base))
    {
        return (TypeRef*)lt;
    }
    if (r->has_const && const_fits(r->const_value, lt->base))
    {
        return (TypeRef*)lt;
    }
    if (l->has_const && const_fits(l->const_value, rt->base))
    {
        return (TypeRef*)rt;
    }
    if (signed_of(lt->base) == signed_of(rt->base))
    {
        return (TypeRef*)(bits_of(lt->base) >= bits_of(rt->base) ? lt : rt);
    }
    s = signed_of(lt->base) ? lt : rt;
    u = signed_of(lt->base) ? rt : lt;
    if (bits_of(u->base) < bits_of(s->base))
    {
        return (TypeRef*)s;       /* every unsigned value fits: safe */
    }
    errorf(S, line, col, "mixing signed '%s' and unsigned '%s' with '%s' can silently give wrong "
                         "results; cast one operand to make your intent explicit",
           tstr(s), tstr(u), op);
    return NULL;
}

static TypeRef* bad_operands(Sema* S, const Expr* e, const TypeRef* l, const TypeRef* r)
{
    if (r != NULL)
    {
        errorf(S, e->line, e->column, "operator '%s' cannot be applied to '%s' and '%s'",
               token_text(e->op), tstr(l), tstr(r));
    }
    else
    {
        errorf(S, e->line, e->column, "operator '%s' cannot be applied to '%s'",
               token_text(e->op), tstr(l));
    }
    return NULL;
}

static void fold_binary(Sema* S, Expr* e, const TypeRef* res)
{
    unsigned long long a, b;
    long long          v = 0;

    if (!e->a->has_const || !e->b->has_const || res == NULL || !is_intT(res))
    {
        return;
    }
    a = (unsigned long long)e->a->const_value;
    b = (unsigned long long)e->b->const_value;
    switch (e->op)
    {
    case TOK_P_PLUS:    v = (long long)(a + b); break;
    case TOK_P_MINUS:   v = (long long)(a - b); break;
    case TOK_P_STAR:    v = (long long)(a * b); break;
    case TOK_P_SLASH:
    case TOK_P_PERCENT:
        if (e->b->const_value == 0)
        {
            errorf(S, e->line, e->column, "division by zero");
            return;
        }
        if (e->b->const_value == -1 && e->a->const_value == LLONG_MIN)
        {
            return;
        }
        v = e->op == TOK_P_SLASH ? e->a->const_value / e->b->const_value
                                 : e->a->const_value % e->b->const_value;
        break;
    case TOK_P_SHL:
        if (e->b->const_value < 0 || e->b->const_value > 62) { return; }
        v = (long long)(a << e->b->const_value);
        break;
    case TOK_P_SHR:
        if (e->b->const_value < 0 || e->b->const_value > 62) { return; }
        v = e->a->const_value >> e->b->const_value;
        break;
    case TOK_P_AMP:     v = (long long)(a & b); break;
    case TOK_P_PIPE:    v = (long long)(a | b); break;
    case TOK_P_CARET:   v = (long long)(a ^ b); break;
    default:            return;
    }
    e->has_const   = 1;
    e->const_value = v;
}

static TypeRef* check_binary(Sema* S, Expr* e)
{
    TypeRef* l = check_value(S, e->a);
    TypeRef* r = check_value(S, e->b);
    TypeRef* res = NULL;
    const char* op = token_text(e->op);
    char     hint[200];

    if (l == NULL || r == NULL)
    {
        return NULL;
    }

    switch (e->op)
    {
    case TOK_P_ANDAND:
    case TOK_P_OROR:
        if (is_scalarT(l) && is_scalarT(r) && l->base != BT_NULL && r->base != BT_NULL)
        {
            return &T_BOOL;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_EQ:
    case TOK_P_NE:
        if (is_numT(l) && is_numT(r))
        {
            return arith_result(S, e->a, e->b, op, e->line, e->column) != NULL ? &T_BOOL : NULL;
        }
        if (is_boolT(l) && is_boolT(r))
        {
            return &T_BOOL;
        }
        if ((is_ptrT(l) || l->base == BT_NULL) && (is_ptrT(r) || r->base == BT_NULL))
        {
            if (l->base == BT_NULL || r->base == BT_NULL ||
                pointer_ok(l, r, hint, sizeof hint) || pointer_ok(r, l, hint, sizeof hint))
            {
                return &T_BOOL;
            }
            errorf(S, e->line, e->column, "cannot compare '%s' with '%s': the pointer types differ",
                   tstr(l), tstr(r));
            return NULL;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_LT: case TOK_P_GT: case TOK_P_LE: case TOK_P_GE:
        if (is_numT(l) && is_numT(r))
        {
            return arith_result(S, e->a, e->b, op, e->line, e->column) != NULL ? &T_BOOL : NULL;
        }
        if (is_ptrT(l) && is_ptrT(r) && same_pointee(l, r))
        {
            return &T_BOOL;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_PLUS:
    case TOK_P_MINUS:
        if (is_numT(l) && is_numT(r))
        {
            res = arith_result(S, e->a, e->b, op, e->line, e->column);
            fold_binary(S, e, res);
            return res;
        }
        if (is_ptrT(l) && is_intT(r))
        {
            if (l->base == BT_VOID && l->pointers == 1)
            {
                errorf(S, e->line, e->column, "arithmetic on 'void*' is not allowed");
                return NULL;
            }
            return l;
        }
        if (e->op == TOK_P_PLUS && is_intT(l) && is_ptrT(r))
        {
            return r;
        }
        if (e->op == TOK_P_MINUS && is_ptrT(l) && is_ptrT(r) && same_pointee(l, r))
        {
            return &T_INT32;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_STAR:
    case TOK_P_SLASH:
        if (is_numT(l) && is_numT(r))
        {
            res = arith_result(S, e->a, e->b, op, e->line, e->column);
            fold_binary(S, e, res);
            return res;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_PERCENT:
    case TOK_P_AMP:
    case TOK_P_PIPE:
    case TOK_P_CARET:
        if (is_boolT(l) && is_boolT(r) && e->op != TOK_P_PERCENT)
        {
            return &T_BOOL;
        }
        if (is_intT(l) && is_intT(r))
        {
            res = arith_result(S, e->a, e->b, op, e->line, e->column);
            fold_binary(S, e, res);
            return res;
        }
        return bad_operands(S, e, l, r);

    case TOK_P_SHL:
    case TOK_P_SHR:
        if (is_intT(l) && is_intT(r))
        {
            res = promote(l);
            fold_binary(S, e, res);
            return res;
        }
        return bad_operands(S, e, l, r);

    default:
        return bad_operands(S, e, l, r);
    }
}

static TypeRef* check_unary(Sema* S, Expr* e)
{
    TypeRef* t = check_value(S, e->a);
    TypeRef* res;

    if (t == NULL)
    {
        return NULL;
    }

    switch (e->op)
    {
    case TOK_P_AMP:
        if (t->is_array_value)
        {
            errorf(S, e->line, e->column, "take the address of an element instead: &array[0]");
            return NULL;
        }
        if (!e->a->is_lvalue)
        {
            errorf(S, e->line, e->column, "cannot take the address of something that is not a variable");
            return NULL;
        }
        res = clone_type(S, t);
        res->pointers++;
        return res;

    case TOK_P_STAR:
        if (!is_ptrT(t))
        {
            errorf(S, e->line, e->column, "cannot dereference '%s': it is not a pointer", tstr(t));
            return NULL;
        }
        if (t->base == BT_VOID && t->pointers == 1)
        {
            errorf(S, e->line, e->column, "cannot dereference 'void*'; cast it to a typed pointer first");
            return NULL;
        }
        res = clone_type(S, t);
        res->pointers--;
        res->is_array_value = 0;
        e->is_lvalue = 1;
        return res;

    case TOK_P_PLUS:
    case TOK_P_MINUS:
        if (!is_numT(t))
        {
            return bad_operands(S, e, t, NULL);
        }
        res = promote(t);
        if (is_intT(res) && e->a->has_const)
        {
            e->has_const   = 1;
            e->const_value = e->op == TOK_P_MINUS ? (long long)(0ULL - (unsigned long long)e->a->const_value)
                                                  : e->a->const_value;
        }
        return res;

    case TOK_P_TILDE:
        if (!is_intT(t))
        {
            return bad_operands(S, e, t, NULL);
        }
        res = promote(t);
        if (e->a->has_const)
        {
            e->has_const   = 1;
            e->const_value = ~e->a->const_value;
        }
        return res;

    case TOK_P_NOT:
        if (!is_scalarT(t) || t->base == BT_NULL)
        {
            return bad_operands(S, e, t, NULL);
        }
        return &T_BOOL;

    case TOK_P_PLUSPLUS:
    case TOK_P_MINUSMINUS:
        if (!e->a->is_lvalue || (t->pointers == 0 && t->is_const))
        {
            errorf(S, e->line, e->column, "'%s' needs a variable that can be modified", token_text(e->op));
            return NULL;
        }
        if (!is_numT(t) && !(is_ptrT(t) && !(t->base == BT_VOID && t->pointers == 1)))
        {
            return bad_operands(S, e, t, NULL);
        }
        return t;

    default:
        return bad_operands(S, e, t, NULL);
    }
}

static TypeRef* check_postfix(Sema* S, Expr* e)
{
    TypeRef* t = check_value(S, e->a);

    if (t == NULL)
    {
        return NULL;
    }
    if (!e->a->is_lvalue || (t->pointers == 0 && t->is_const))
    {
        errorf(S, e->line, e->column, "'%s' needs a variable that can be modified", token_text(e->op));
        return NULL;
    }
    if (!is_numT(t) && !(is_ptrT(t) && !(t->base == BT_VOID && t->pointers == 1)))
    {
        return bad_operands(S, e, t, NULL);
    }
    return t;
}

static TypeRef* check_assign(Sema* S, Expr* e)
{
    TypeRef*    tt = check_value(S, e->a);
    TypeRef*    vt = check_value(S, e->b);
    const char* op = token_text(e->op);

    if (tt == NULL || vt == NULL)
    {
        return NULL;
    }
    if (tt->is_array_value)
    {
        errorf(S, e->line, e->column, "cannot assign to an array; assign its elements");
        return NULL;
    }
    if (!e->a->is_lvalue)
    {
        errorf(S, e->line, e->column, "the left side of '%s' is not something that can be assigned to", op);
        return NULL;
    }
    if (tt->pointers == 0 && tt->is_const)
    {
        errorf(S, e->line, e->column, "cannot assign to a const variable");
        return NULL;
    }
    if (is_classval(tt))
    {
        errorf(S, e->line, e->column, "objects cannot be assigned; assign their fields or use pointers");
        return NULL;
    }

    if (e->op == TOK_P_ASSIGN)
    {
        convert_check(S, tt, e->b, "assignment");
        return tt;
    }

    switch (e->op)
    {
    case TOK_P_PLUS_ASSIGN:
    case TOK_P_MINUS_ASSIGN:
        if (is_ptrT(tt) && is_intT(vt) && !(tt->base == BT_VOID && tt->pointers == 1))
        {
            return tt;
        }
        /* fall through to the numeric check */
    case TOK_P_STAR_ASSIGN:
    case TOK_P_SLASH_ASSIGN:
        if (!is_numT(tt) || !is_numT(vt))
        {
            return bad_operands(S, e, tt, vt);
        }
        break;
    case TOK_P_AMP_ASSIGN:
    case TOK_P_PIPE_ASSIGN:
    case TOK_P_CARET_ASSIGN:
        if (is_boolT(tt) && is_boolT(vt))
        {
            return tt;
        }
        /* fall through */
    default:
        if (!is_intT(tt) || !is_intT(vt))
        {
            return bad_operands(S, e, tt, vt);
        }
        break;
    }
    if (is_intT(tt) && is_floatT(vt))
    {
        errorf(S, e->line, e->column, "cannot apply a float to an integer variable with '%s'; "
                                      "write a cast if the fraction should be dropped", op);
        return NULL;
    }
    return tt;
}

static void check_call_args(Sema* S, const Expr* call, const FuncDecl* f, Expr** args, int nargs)
{
    int i;
    int fixed = f->nparams;

    if (nargs < fixed || (!f->variadic && nargs > fixed))
    {
        errorf(S, call->line, call->column, "'%s' takes %s%d argument%s but %d %s given", f->name,
               f->variadic ? "at least " : "", fixed, fixed == 1 ? "" : "s", nargs,
               nargs == 1 ? "was" : "were");
        return;
    }
    for (i = 0; i < nargs; i++)
    {
        if (args[i]->sem_type == NULL)
        {
            continue;
        }
        if (i < fixed)
        {
            char ctx[120];
            snprintf(ctx, sizeof ctx, "argument %d of '%s'", i + 1, f->name);
            convert_check(S, param_type(S, f->params[i]), args[i], ctx);
        }
        else if (is_classval(args[i]->sem_type) || is_voidval(args[i]->sem_type))
        {
            errorf(S, args[i]->line, args[i]->column, "argument %d of '%s' cannot be an object or void",
                   i + 1, f->name);
        }
    }
}

static const char* describe_args(Expr** args, int nargs)
{
    static char buf[256];
    int         i;
    size_t      n = 0;

    buf[0] = '\0';
    for (i = 0; i < nargs; i++)
    {
        int w = snprintf(buf + n, sizeof buf - n, "%s%s", i > 0 ? ", " : "", tstr(args[i]->sem_type));
        if (w < 0 || (size_t)w >= sizeof buf - n)
        {
            break;
        }
        n += (size_t)w;
    }
    return buf;
}

/* Chooses the constructor for 'Class name(args)' / 'new Class(args)'.
   Arguments must already be checked. Returns 1 on success (*out may be NULL
   when the class declares no constructors: the implicit default). */
static int resolve_ctor(Sema* S, ClassInfo* ci, Expr** args, int nargs, int line, int col,
                        FuncDecl** out)
{
    ClassDecl* cd = ci->decl;
    FuncDecl*  exact  = NULL;
    FuncDecl*  viable = NULL;
    FuncDecl*  only   = NULL;
    FuncDecl*  chosen;
    int        same_count = 0;
    int        i, j;

    *out = NULL;
    for (j = 0; j < nargs; j++)
    {
        if (args[j]->sem_type == NULL)
        {
            return 0;             /* an error was already reported */
        }
    }

    if (cd->nctors == 0)
    {
        if (nargs == 0)
        {
            return 1;
        }
        errorf(S, line, col, "class '%s' declares no constructor, so it cannot take arguments", cd->name);
        return 0;
    }

    for (i = 0; i < cd->nctors; i++)
    {
        FuncDecl* f = cd->ctors[i];
        int       all_ok = 1;
        int       all_exact = 1;

        if (f->nparams != nargs)
        {
            continue;
        }
        same_count++;
        only = f;
        for (j = 0; j < nargs; j++)
        {
            char     hint[200];
            TypeRef* pt = param_type(S, f->params[j]);
            if (!implicit_ok(pt, args[j], hint, sizeof hint))
            {
                all_ok = 0;
                break;
            }
            if (!type_equal(pt, args[j]->sem_type))
            {
                all_exact = 0;
            }
        }
        if (all_ok && all_exact)
        {
            exact = f;
            break;
        }
        if (all_ok && viable == NULL)
        {
            viable = f;
        }
    }

    chosen = exact != NULL ? exact : viable;
    if (chosen != NULL)
    {
        if (chosen->access == ACC_PRIVATE && S->cls != cd)
        {
            errorf(S, line, col, "this constructor of '%s' is private", cd->name);
            return 0;
        }
        *out = chosen;
        return 1;
    }

    if (same_count == 1)
    {
        for (j = 0; j < nargs; j++)
        {
            char ctx[160];
            snprintf(ctx, sizeof ctx, "argument %d of the constructor of '%s'", j + 1, cd->name);
            convert_check(S, param_type(S, only->params[j]), args[j], ctx);
        }
        return 0;
    }
    errorf(S, line, col, "no constructor of '%s' accepts (%s)", cd->name, describe_args(args, nargs));
    return 0;
}

static TypeRef* check_call(Sema* S, Expr* e)
{
    TypeRef*  ct = check_expr_any(S, e->a);
    FuncDecl* f;
    int       i;

    for (i = 0; i < e->nargs; i++)
    {
        check_value(S, e->args[i]);
    }
    if (ct == NULL)
    {
        return NULL;
    }
    e->a->sem_type = ct;
    if (ct != &T_FUNC)
    {
        errorf(S, e->line, e->column, "this is not a function and cannot be called");
        return NULL;
    }
    f = e->a->func;
    if (f->is_interrupt)
    {
        errorf(S, e->line, e->column, "'%s' is an interrupt handler: the hardware calls it, so it cannot be "
                                      "called from code", f->name);
    }
    e->func          = f;
    e->owner         = f->owner;
    e->implicit_this = e->a->implicit_this;
    e->via_pointer   = e->a->via_pointer;
    check_call_args(S, e, f, e->args, e->nargs);
    return f->ret != NULL ? f->ret : &T_VOID;
}

static TypeRef* check_member(Sema* S, Expr* e)
{
    TypeRef*   bt = check_value(S, e->a);
    ClassInfo* ci;
    VarDecl*   field;
    FuncDecl*  method;

    if (bt == NULL)
    {
        return NULL;
    }
    if (is_classval(bt))
    {
        e->via_pointer = 0;
    }
    else if (bt->base == BT_CLASS && bt->pointers == 1)
    {
        e->via_pointer = 1;
    }
    else
    {
        errorf(S, e->line, e->column, "'.' needs an object or a pointer to an object, not '%s'", tstr(bt));
        return NULL;
    }

    ci = find_class(S, bt->class_name);
    if (ci == NULL)
    {
        return NULL;
    }
    e->owner = ci->decl;

    field = find_field(ci->decl, e->text);
    if (field != NULL)
    {
        check_member_access(S, ci->decl, field->access, e->text, e->line, e->column);
        e->sym = SYM_FIELD;
        e->var = field;
        return var_value_type(S, field, e);
    }
    method = find_method(ci->decl, e->text);
    if (method != NULL)
    {
        check_member_access(S, ci->decl, method->access, e->text, e->line, e->column);
        e->sym  = SYM_METHOD;
        e->func = method;
        return &T_FUNC;
    }
    errorf(S, e->line, e->column, "class '%s' has no member '%s'", ci->decl->name, e->text);
    return NULL;
}

static TypeRef* check_expr_any(Sema* S, Expr* e)
{
    TypeRef* t = NULL;

    switch (e->kind)
    {
    case EX_INT:
    {
        unsigned long long v;
        int is_dec = !(e->text[0] == '0' && (e->text[1] == 'x' || e->text[1] == 'X' ||
                                             e->text[1] == 'b' || e->text[1] == 'B'));
        if (parse_int_literal(e->text, &v))
        {
            errorf(S, e->line, e->column, "integer literal '%s' is too large", e->text);
            return NULL;
        }
        if (v <= (unsigned long long)INT32_MAX)      { t = &T_INT32; }
        else if (!is_dec && v <= UINT32_MAX)         { t = &T_UINT32; }
        else if (v <= (unsigned long long)INT64_MAX) { t = &T_INT64; }
        else if (!is_dec)                            { t = &T_UINT64; }
        else
        {
            errorf(S, e->line, e->column, "decimal literal '%s' is too large; write it in hex "
                                          "to get an unsigned 64-bit value", e->text);
            return NULL;
        }
        if (v <= (unsigned long long)INT64_MAX)
        {
            e->has_const   = 1;
            e->const_value = (long long)v;
        }
        return t;
    }

    case EX_CHAR:
        e->has_const   = 1;
        e->const_value = parse_char_literal(e->text);
        return &T_UINT8;

    case EX_FLOAT:  return &T_FLOAT;
    case EX_STRING: return &T_CSTR;
    case EX_BOOL:   return &T_BOOL;
    case EX_NULL:   return &T_NULL;

    case EX_THIS:
        if (S->cls == NULL)
        {
            errorf(S, e->line, e->column, "'this' can only be used inside a class");
            return NULL;
        }
        return make_class_ptr(S, S->cls->name, 1);

    case EX_IDENT:   return check_ident(S, e);
    case EX_UNARY:   return check_unary(S, e);
    case EX_POSTFIX: return check_postfix(S, e);
    case EX_BINARY:  return check_binary(S, e);
    case EX_ASSIGN:  return check_assign(S, e);
    case EX_CALL:    return check_call(S, e);
    case EX_MEMBER:  return check_member(S, e);

    case EX_COND:
    {
        TypeRef* ct = check_value(S, e->a);
        TypeRef* tt = check_value(S, e->b);
        TypeRef* ft = check_value(S, e->c);

        if (ct != NULL && (!is_scalarT(ct) || ct->base == BT_NULL))
        {
            errorf(S, e->a->line, e->a->column, "the condition of '?:' must be bool, a number or a pointer");
        }
        if (tt == NULL || ft == NULL)
        {
            return NULL;
        }
        if (type_equal(tt, ft))                      { return tt; }
        if (is_numT(tt) && is_numT(ft))              { return arith_result(S, e->b, e->c, "?:", e->line, e->column); }
        if (tt->base == BT_NULL && is_ptrT(ft))      { return ft; }
        if (ft->base == BT_NULL && is_ptrT(tt))      { return tt; }
        errorf(S, e->line, e->column, "the two branches of '?:' have different types ('%s' and '%s')",
               tstr(tt), tstr(ft));
        return NULL;
    }

    case EX_INDEX:
    {
        TypeRef* bt = check_value(S, e->a);
        TypeRef* it = check_value(S, e->b);

        if (bt == NULL || it == NULL)
        {
            return NULL;
        }
        if (!is_ptrT(bt))
        {
            errorf(S, e->line, e->column, "cannot index '%s': it is not an array or pointer", tstr(bt));
            return NULL;
        }
        if (!is_intT(it))
        {
            errorf(S, e->b->line, e->b->column, "an array index must be an integer, not '%s'", tstr(it));
            return NULL;
        }
        if (bt->base == BT_VOID && bt->pointers == 1)
        {
            errorf(S, e->line, e->column, "cannot index 'void*'; cast it to a typed pointer first");
            return NULL;
        }
        t = clone_type(S, bt);
        t->pointers--;
        t->is_array_value = 0;
        e->is_lvalue = 1;
        return t;
    }

    case EX_CAST:
    {
        TypeRef* ft = check_value(S, e->a);
        char     hint[200];

        check_type_ref(S, e->type);
        if (ft == NULL)
        {
            return e->type;
        }
        if (e->type->pointers > 0 && is_intT(ft) && e->a->has_const && e->a->const_value >= 0)
        {
            return e->type;       /* a constant address: (volatile uint32*)0x40020014 */
        }
        if (!explicit_ok(e->type, ft, hint, sizeof hint))
        {
            errorf(S, e->line, e->column, "cannot cast '%s' to '%s': %s", tstr(ft), tstr(e->type), hint);
            return NULL;
        }
        return e->type;
    }

    case EX_SIZEOF:
        if (e->type != NULL)
        {
            check_type_ref(S, e->type);
            if (is_voidval(e->type))
            {
                errorf(S, e->line, e->column, "sizeof(void) is not allowed");
                return NULL;
            }
        }
        else
        {
            check_value(S, e->a);
        }
        return &T_UINT32;

    case EX_NEW:
    {
        ClassInfo* ci = find_class(S, e->text);
        FuncDecl*  ctor = NULL;
        int        i;

        for (i = 0; i < e->nargs; i++)
        {
            check_value(S, e->args[i]);
        }
        if (ci == NULL)
        {
            return NULL;
        }
        if (!class_visible(S, ci))
        {
            errorf(S, e->line, e->column, "class '%s' is marked 'private', so it can only be used inside %s",
                   e->text, ci->unit->filename);
        }
        if (!resolve_ctor(S, ci, e->args, e->nargs, e->line, e->column, &ctor))
        {
            return make_class_ptr(S, ci->decl->name, 1);    /* keep going with a usable type */
        }
        e->func  = ctor;
        e->owner = ci->decl;
        return make_class_ptr(S, ci->decl->name, 1);
    }
    }
    return NULL;
}

static TypeRef* check_expr(Sema* S, Expr* e)
{
    TypeRef* t = check_expr_any(S, e);

    if (t == &T_FUNC)
    {
        errorf(S, e->line, e->column, "'%s' is a function; call it with '()'",
               e->kind == EX_IDENT || e->kind == EX_MEMBER ? e->text : "this");
        t = NULL;
    }
    e->sem_type = t;
    return t;
}

/* Like check_expr, but a void result is an error (the value is needed). */
static TypeRef* check_value(Sema* S, Expr* e)
{
    TypeRef* t;

    /* callee position is handled by check_call through check_expr_any */
    t = check_expr_any(S, e);
    if (t == &T_FUNC)
    {
        /* only check_call may see a function; recheck through check_expr for the message */
        e->sem_type = NULL;
        errorf(S, e->line, e->column, "'%s' is a function; call it with '()'",
               e->kind == EX_IDENT || e->kind == EX_MEMBER ? e->text : "this");
        return NULL;
    }
    e->sem_type = t;
    if (t != NULL && is_voidval(t))
    {
        errorf(S, e->line, e->column, "this call returns nothing (void), so it cannot be used as a value");
        e->sem_type = NULL;
        return NULL;
    }
    return t;
}

/* ======================================================================
   Declarations
   ====================================================================== */

static void check_signature(Sema* S, FuncDecl* f)
{
    int i, j;

    if (f->is_interrupt)
    {
        if (f->ret == NULL || !is_voidval(f->ret))
        {
            errorf(S, f->line, f->column, "interrupt handler '%s' must return void", f->name);
        }
        if (f->nparams != 0)
        {
            errorf(S, f->line, f->column, "interrupt handler '%s' takes no parameters (the hardware passes none)",
                   f->name);
        }
        if (f->access == ACC_PRIVATE)
        {
            errorf(S, f->line, f->column, "interrupt handler '%s' cannot be 'private': the interrupt vector "
                                          "table must be able to link to it", f->name);
        }
    }

    if (f->ret != NULL)
    {
        check_type_ref(S, f->ret);
        if (is_classval(f->ret))
        {
            errorf(S, f->ret->line, f->ret->column,
                   "'%s' cannot return an object by value; return a pointer", f->name);
        }
    }
    for (i = 0; i < f->nparams; i++)
    {
        Param* pr = f->params[i];

        check_type_ref(S, pr->type);
        if (is_voidval(pr->type))
        {
            errorf(S, pr->line, pr->column, "a parameter cannot have type 'void'");
        }
        else if (is_classval(pr->type) && !pr->is_array)
        {
            errorf(S, pr->line, pr->column,
                   "parameter '%s' is an object; pass a pointer instead (objects are never copied)",
                   pr->name != NULL ? pr->name : "");
        }
        if (pr->name != NULL)
        {
            for (j = 0; j < i; j++)
            {
                if (f->params[j]->name != NULL && strcmp(f->params[j]->name, pr->name) == 0)
                {
                    errorf(S, pr->line, pr->column, "parameter '%s' is declared twice", pr->name);
                    break;
                }
            }
        }
    }
}

/* Creating or deleting an object runs its destructor, so a private one
   may only be used from inside its own class. */
static void check_dtor_access(Sema* S, const ClassDecl* cd, int line, int col)
{
    if (cd->dtor != NULL && cd->dtor->access == ACC_PRIVATE && S->cls != cd)
    {
        errorf(S, line, col, "the destructor of '%s' is marked 'private', so objects of it can only be "
                             "created or deleted inside the class", cd->name);
    }
}

/* 'volatile uint32 REG at 0x40020014;' and 'Uart UART1 at 0x40011000;': hardware at a
   fixed address. Nothing is allocated or constructed, so the rules are strict. */
static void check_placement(Sema* S, VarDecl* v)
{
    TypeRef* at = check_value(S, v->at_address);

    if (at != NULL)
    {
        if (!is_intT(at) || !v->at_address->has_const)
        {
            errorf(S, v->at_address->line, v->at_address->column,
                   "the address after 'at' must be a constant integer");
        }
        else if (v->at_address->const_value < 0)
        {
            errorf(S, v->at_address->line, v->at_address->column, "the address after 'at' cannot be negative");
        }
    }
    if (v->init != NULL || v->has_init_list)
    {
        errorf(S, v->line, v->column, "'%s' is placed at a fixed address, so it cannot have an initialiser "
                                      "(it is hardware, not memory the program owns)", v->name);
    }
    if (v->is_object)
    {
        ClassInfo* ci = find_class(S, v->type->class_name);
        if (ci != NULL)
        {
            const ClassDecl* cd = ci->decl;
            int              i;

            if (cd->nctors > 0 || cd->dtor != NULL)
            {
                errorf(S, v->line, v->column, "class '%s' has a constructor or destructor, so an object of it "
                       "cannot be placed at a fixed address (hardware is not constructed)", cd->name);
            }
            for (i = 0; i < cd->nmembers; i++)
            {
                const Member* m = cd->members[i];
                if (m->kind != MEM_FIELD)
                {
                    continue;
                }
                if (m->field->is_object)
                {
                    errorf(S, v->line, v->column, "class '%s' embeds the object '%s', so it cannot be placed "
                           "at a fixed address", cd->name, m->field->name);
                }
                else if (m->field->type->pointers == 0 && !m->field->type->is_volatile)
                {
                    errorf(S, v->line, v->column, "field '%s' of '%s' must be 'volatile' because objects of it "
                           "are placed at a fixed address", m->field->name, cd->name);
                }
            }
        }
    }
    else if (!v->type->is_volatile)
    {
        errorf(S, v->line, v->column, "'%s' is placed at a fixed address, so its type must be 'volatile'",
               v->name);
    }
}

static void check_var_decl(Sema* S, VarDecl* v, VarContext ctx)
{
    TypeRef*   t = v->type;
    ClassInfo* ci;
    int        i;

    check_type_ref(S, t);
    if (ctx != VC_LOCAL)
    {
        check_c_name(S, v->name, v->line, v->column);     /* locals are checked in add_local */
    }
    if (ctx == VC_FIELD)
    {
        check_placed_clash(S, v->name, v->line, v->column);
    }

    if (v->is_array && v->array_size != NULL)
    {
        TypeRef* st = check_value(S, v->array_size);
        if (st != NULL)
        {
            if (!is_intT(st) || !v->array_size->has_const)
            {
                errorf(S, v->array_size->line, v->array_size->column,
                       "the size of array '%s' must be a constant integer", v->name);
            }
            else if (v->array_size->const_value <= 0)
            {
                errorf(S, v->array_size->line, v->array_size->column,
                       "the size of array '%s' must be greater than zero", v->name);
            }
            else
            {
                v->array_len = v->array_size->const_value;
            }
        }
    }

    if (v->at_address != NULL)
    {
        check_placement(S, v);
        if (v->is_object)
        {
            ci = find_class(S, t->class_name);       /* placed objects are not constructed */
            if (ci != NULL)
            {
                v->cls = ci->decl;
            }
        }
    }
    else if (v->is_object)
    {
        ci = find_class(S, t->class_name);
        if (ci != NULL)
        {
            v->cls = ci->decl;
            check_dtor_access(S, ci->decl, v->line, v->column);
            if (ctx == VC_FIELD)
            {
                resolve_ctor(S, ci, NULL, 0, v->line, v->column, &v->ctor);
            }
            else
            {
                for (i = 0; i < v->nctor_args; i++)
                {
                    check_value(S, v->ctor_args[i]);
                }
                resolve_ctor(S, ci, v->ctor_args, v->nctor_args, v->line, v->column, &v->ctor);
            }
        }
    }

    if (v->init != NULL)
    {
        if (v->is_array)
        {
            errorf(S, v->init->line, v->init->column, "array '%s' needs a '{ }' initialiser", v->name);
        }
        else if (check_value(S, v->init) != NULL)
        {
            char c[160];
            snprintf(c, sizeof c, "the initialiser of '%s'", v->name);
            convert_check(S, t, v->init, c);
            if (ctx == VC_GLOBAL && !is_const_expr(v->init))
            {
                errorf(S, v->init->line, v->init->column,
                       "the initialiser of global '%s' must be a constant", v->name);
            }
        }
    }

    if (v->has_init_list)
    {
        for (i = 0; i < v->ninit; i++)
        {
            Expr* x = v->init_list[i];
            if (check_value(S, x) != NULL)
            {
                char c[160];
                snprintf(c, sizeof c, "the initialiser of array '%s'", v->name);
                convert_check(S, t, x, c);
                if (ctx == VC_GLOBAL && !is_const_expr(x))
                {
                    errorf(S, x->line, x->column,
                           "the initialiser of global '%s' must be constants", v->name);
                }
            }
        }
        if (v->array_size == NULL)
        {
            if (v->ninit == 0)
            {
                errorf(S, v->line, v->column, "array '%s' needs at least one element", v->name);
            }
            v->array_len = v->ninit;
        }
        else if (v->array_len > 0 && v->ninit > v->array_len)
        {
            errorf(S, v->line, v->column, "too many initialisers: array '%s' holds %lld element%s",
                   v->name, v->array_len, v->array_len == 1 ? "" : "s");
        }
    }

    if (t->is_const && t->pointers == 0)
    {
        if (ctx == VC_FIELD)
        {
            errorf(S, v->line, v->column,
                   "const fields are not supported yet ('%s' could never be assigned)", v->name);
        }
        else if (!v->is_object && !v->is_array && v->init == NULL && v->at_address == NULL)
        {
            errorf(S, v->line, v->column, "'%s' is const and needs an initialiser", v->name);
        }
    }

    if (ctx == VC_LOCAL)
    {
        add_local(S, v->name, v, NULL, v->line, v->column);
    }
}

/* ======================================================================
   Statements
   ====================================================================== */

static void check_stmt(Sema* S, Stmt* st);
static int  always_returns(const Stmt* s);

static int is_true_const(const Expr* e)
{
    if (e == NULL)
    {
        return 0;
    }
    return (e->kind == EX_BOOL && e->text[0] == 't') || (e->kind == EX_INT && e->has_const && e->const_value != 0);
}

/* does a 'break' inside s leave the loop/switch that contains s? */
static int has_break(const Stmt* s)
{
    int i;
    switch (s->kind)
    {
    case ST_BREAK: return 1;
    case ST_BLOCK:
        for (i = 0; i < s->nstmts; i++)
        {
            if (has_break(s->stmts[i])) { return 1; }
        }
        return 0;
    case ST_IF:
        return has_break(s->body) || (s->else_body != NULL && has_break(s->else_body));
    case ST_CRITICAL:
        return has_break(s->body);
    default:
        return 0;      /* nested loops and switches own their breaks */
    }
}

static int list_always_returns(Stmt* const* list, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        if (always_returns(list[i])) { return 1; }
    }
    return 0;
}

static int always_returns(const Stmt* s)
{
    int i;
    switch (s->kind)
    {
    case ST_RETURN: return 1;
    case ST_BLOCK:  return list_always_returns(s->stmts, s->nstmts);
    case ST_IF:     return s->else_body != NULL && always_returns(s->body) && always_returns(s->else_body);
    case ST_WHILE:  return is_true_const(s->expr) && !has_break(s->body);
    case ST_FOR:    return (s->expr == NULL || is_true_const(s->expr)) && !has_break(s->body);
    case ST_DO:     return always_returns(s->body);
    case ST_CRITICAL: return always_returns(s->body);
    case ST_SWITCH:
    {
        int has_default = 0;
        for (i = 0; i < s->nsections; i++)
        {
            const SwitchSection* sec = s->sections[i];
            int                  j;
            if (sec->has_default) { has_default = 1; }
            if (sec->nstmts == 0 || !list_always_returns(sec->stmts, sec->nstmts))
            {
                return 0;
            }
            for (j = 0; j < sec->nstmts; j++)
            {
                if (has_break(sec->stmts[j])) { return 0; }
            }
        }
        return has_default;
    }
    default:        return 0;
    }
}

/* Control can never reach the end of s (it breaks, continues or returns). */
static int terminates(const Stmt* s)
{
    int i;
    switch (s->kind)
    {
    case ST_RETURN: case ST_BREAK: case ST_CONTINUE:
        return 1;
    case ST_BLOCK:
        for (i = 0; i < s->nstmts; i++)
        {
            if (terminates(s->stmts[i])) { return 1; }
        }
        return 0;
    case ST_IF:
        return s->else_body != NULL && terminates(s->body) && terminates(s->else_body);
    case ST_CRITICAL:
        return terminates(s->body);
    default:
        return always_returns(s);
    }
}

static void check_condition(Sema* S, Expr* e)
{
    TypeRef* t = check_value(S, e);

    if (t == NULL)
    {
        return;
    }
    if (e->kind == EX_ASSIGN)
    {
        errorf(S, e->line, e->column,
               "an assignment is used as a condition; did you mean '=='? "
               "(assign in a separate statement if you really want this)");
        return;
    }
    if (!is_scalarT(t) || t->base == BT_NULL)
    {
        errorf(S, e->line, e->column, "a condition must be bool, a number or a pointer, not '%s'", tstr(t));
    }
}

/* An expression used as a statement must do something. */
static void check_effect_expr(Sema* S, Expr* e)
{
    int effect;

    if (check_expr(S, e) == NULL)
    {
        return;
    }
    effect = e->kind == EX_CALL || e->kind == EX_ASSIGN || e->kind == EX_POSTFIX ||
             (e->kind == EX_UNARY && (e->op == TOK_P_PLUSPLUS || e->op == TOK_P_MINUSMINUS));
    if (e->kind == EX_NEW)
    {
        errorf(S, e->line, e->column, "the result of 'new' is thrown away, which leaks the object");
    }
    else if (!effect)
    {
        errorf(S, e->line, e->column, "this expression has no effect");
    }
}

static void check_sub(Sema* S, Stmt* st)
{
    push_scope(S);
    check_stmt(S, st);
    pop_scope(S);
}

static void check_switch(Sema* S, Stmt* st)
{
    TypeRef*   vt = check_value(S, st->expr);
    int        ok = vt != NULL;
    long long* seen = NULL;
    int        nseen = 0;
    int        saw_default = 0;
    int        i, j, k;

    if (ok && !is_intT(vt))
    {
        errorf(S, st->expr->line, st->expr->column,
               "'switch' needs an integer or char value, not '%s'", tstr(vt));
        ok = 0;
    }

    S->switch_depth++;
    for (i = 0; i < st->nsections; i++)
    {
        SwitchSection* sec = st->sections[i];

        for (j = 0; j < sec->nlabels; j++)
        {
            Expr* l = sec->labels[j];
            if (check_value(S, l) == NULL)
            {
                continue;
            }
            if (!l->has_const)
            {
                errorf(S, l->line, l->column, "a 'case' value must be a constant integer or char");
                continue;
            }
            if (!ok)
            {
                continue;
            }
            if (!const_fits(l->const_value, vt->base))
            {
                errorf(S, l->line, l->column, "case value %lld does not fit in '%s'", l->const_value, tstr(vt));
                continue;
            }
            for (k = 0; k < nseen; k++)
            {
                if (seen[k] == l->const_value)
                {
                    errorf(S, l->line, l->column, "case value %lld appears twice in this switch", l->const_value);
                    break;
                }
            }
            if (k == nseen)
            {
                seen = (long long*)realloc(seen, (size_t)(nseen + 1) * sizeof(long long));
                if (seen == NULL) { fprintf(stderr, "mica: fatal: out of memory\n"); exit(3); }
                seen[nseen++] = l->const_value;
            }
        }
        if (sec->has_default)
        {
            if (saw_default)
            {
                errorf(S, sec->line, sec->column, "'default' appears twice in this switch");
            }
            saw_default = 1;
        }

        push_scope(S);
        for (j = 0; j < sec->nstmts; j++)
        {
            check_stmt(S, sec->stmts[j]);
        }
        pop_scope(S);

        if (sec->nstmts > 0)
        {
            int ends = 0;
            for (j = 0; j < sec->nstmts; j++)
            {
                if (terminates(sec->stmts[j])) { ends = 1; }
            }
            if (!ends)
            {
                errorf(S, sec->line, sec->column,
                       "this 'case' section would fall through into the next one; "
                       "end it with 'break', 'return' or 'continue'");
            }
        }
    }
    S->switch_depth--;
    free(seen);
}

static void check_stmt(Sema* S, Stmt* st)
{
    int i;

    switch (st->kind)
    {
    case ST_BLOCK:
        push_scope(S);
        for (i = 0; i < st->nstmts; i++)
        {
            check_stmt(S, st->stmts[i]);
        }
        pop_scope(S);
        break;

    case ST_VAR:
        check_var_decl(S, st->var, VC_LOCAL);
        break;

    case ST_IF:
        check_condition(S, st->expr);
        check_sub(S, st->body);
        if (st->else_body != NULL)
        {
            check_sub(S, st->else_body);
        }
        break;

    case ST_WHILE:
        check_condition(S, st->expr);
        S->loop_depth++;
        check_sub(S, st->body);
        S->loop_depth--;
        break;

    case ST_DO:
        S->loop_depth++;
        check_sub(S, st->body);
        S->loop_depth--;
        check_condition(S, st->expr);
        break;

    case ST_FOR:
        push_scope(S);
        if (st->init != NULL)
        {
            if (st->init->kind == ST_VAR)
            {
                check_var_decl(S, st->init->var, VC_LOCAL);
            }
            else
            {
                check_effect_expr(S, st->init->expr);
            }
        }
        if (st->expr != NULL)
        {
            check_condition(S, st->expr);
        }
        if (st->step != NULL)
        {
            check_effect_expr(S, st->step);
        }
        S->loop_depth++;
        check_sub(S, st->body);
        S->loop_depth--;
        pop_scope(S);
        break;

    case ST_SWITCH:
        check_switch(S, st);
        break;

    case ST_CRITICAL:
        check_stmt(S, st->body);          /* a block: it has its own scope */
        break;

    case ST_RETURN:
        if (st->expr != NULL)
        {
            if (check_value(S, st->expr) != NULL)
            {
                if (is_voidval(S->ret))
                {
                    errorf(S, st->line, st->column, "'%s' returns nothing (void), so 'return' cannot have a value",
                           S->func->name);
                }
                else
                {
                    convert_check(S, S->ret, st->expr, "the return value");
                }
            }
        }
        else if (!is_voidval(S->ret))
        {
            errorf(S, st->line, st->column, "'%s' must return a value of type '%s'", S->func->name, tstr(S->ret));
        }
        break;

    case ST_BREAK:
        if (S->loop_depth == 0 && S->switch_depth == 0)
        {
            errorf(S, st->line, st->column, "'break' is only allowed inside a loop or a switch");
        }
        break;

    case ST_CONTINUE:
        if (S->loop_depth == 0)
        {
            errorf(S, st->line, st->column, "'continue' is only allowed inside a loop");
        }
        break;

    case ST_DELETE:
    {
        TypeRef* t = check_value(S, st->expr);
        if (t != NULL && !(t->base == BT_CLASS && t->pointers == 1))
        {
            errorf(S, st->line, st->column,
                   "'delete' needs a pointer to an object created with 'new', not '%s'", tstr(t));
        }
        else if (t != NULL)
        {
            ClassInfo* dc = find_class(S, t->class_name);
            if (dc != NULL)
            {
                check_dtor_access(S, dc->decl, st->line, st->column);
            }
        }
        break;
    }

    case ST_EXPR:
        check_effect_expr(S, st->expr);
        break;

    case ST_EMPTY:
        break;
    }
}

/* ======================================================================
   Functions, classes and the driver
   ====================================================================== */

static void check_function(Sema* S, FuncDecl* f, ClassDecl* cls)
{
    int i;
    int is_main = f->kind == FK_FUNCTION && strcmp(f->name, "main") == 0;

    S->func         = f;
    S->cls          = cls;
    S->loop_depth   = 0;
    S->switch_depth = 0;
    S->ret          = f->ret != NULL ? f->ret : &T_VOID;
    S->nlocals      = 0;
    S->nmarks       = 0;

    push_scope(S);
    for (i = 0; i < f->nparams; i++)
    {
        int j;
        int duplicate = 0;
        if (f->params[i]->name == NULL)
        {
            continue;
        }
        for (j = 0; j < i; j++)      /* duplicates were already reported by check_signature */
        {
            if (f->params[j]->name != NULL && strcmp(f->params[j]->name, f->params[i]->name) == 0)
            {
                duplicate = 1;
            }
        }
        if (!duplicate)
        {
            add_local(S, f->params[i]->name, NULL, f->params[i], f->params[i]->line, f->params[i]->column);
        }
    }
    for (i = 0; i < f->body->nstmts; i++)
    {
        check_stmt(S, f->body->stmts[i]);
    }
    pop_scope(S);

    if (f->ret != NULL && !is_voidval(f->ret) && !is_main && !always_returns(f->body))
    {
        errorf(S, f->line, f->column, "'%s' can reach its end without returning a value", f->name);
    }
    S->func = NULL;
    S->cls  = NULL;
}

static int same_signature(const FuncDecl* a, const FuncDecl* b)
{
    int i;

    if (a->nparams != b->nparams || a->variadic != b->variadic)
    {
        return 0;
    }
    if ((a->ret == NULL) != (b->ret == NULL) || (a->ret != NULL && !type_equal(a->ret, b->ret)))
    {
        return 0;
    }
    for (i = 0; i < a->nparams; i++)
    {
        if (!type_equal(a->params[i]->type, b->params[i]->type) ||
            a->params[i]->is_array != b->params[i]->is_array)
        {
            return 0;
        }
    }
    return 1;
}

static void register_global(Sema* S, const char* name, VarDecl* var, FuncDecl* func, int line, int col)
{
    GlobalSym* g = find_global(S, name);

    if (func == NULL || func->kind != FK_EXTERN)
    {
        check_c_name(S, name, line, col);      /* extern names are C library names: allowed */
    }
    if (g != NULL)
    {
        if (func != NULL && g->func != NULL && func->kind == FK_EXTERN && g->func->kind == FK_EXTERN)
        {
            /* The same extern declared twice is fine. A different declaration replaces the
               earlier one: files are read home config first, then the project, so a project
               can override a default (e.g. change the type a library function is used with). */
            if (!same_signature(func, g->func))
            {
                g->func = func;
                g->unit = S->unit;
            }
            return;
        }
        errorf(S, line, col, "'%s' is already declared (see %s(%d,%d))", name, g->unit->filename,
               g->func != NULL ? g->func->line : g->var->line,
               g->func != NULL ? g->func->column : g->var->column);
        return;
    }
    g = (GlobalSym*)arena_alloc(S->arena, sizeof(GlobalSym));
    g->name = name;
    g->var  = var;
    g->func = func;
    g->unit = S->unit;
    ptrlist_push(S->arena, &S->globals, g);
}

static void visit_class(Sema* S, ClassInfo* ci)
{
    int i;

    ci->state = 1;
    for (i = 0; i < ci->decl->nmembers; i++)
    {
        const Member* m = ci->decl->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && !m->field->is_array)
        {
            ClassInfo* fc = find_class(S, m->field->type->class_name);
            if (fc == NULL)
            {
                continue;
            }
            if (fc->state == 1)
            {
                S->unit = ci->unit;
                errorf(S, m->field->line, m->field->column,
                       "class '%s' contains itself (through field '%s'); use a pointer for the link",
                       ci->decl->name, m->field->name);
            }
            else if (fc->state == 0)
            {
                visit_class(S, fc);
            }
        }
    }
    ci->state = 2;
}

static void check_class_declaration(Sema* S, ClassInfo* ci)
{
    ClassDecl* cd = ci->decl;
    int        i, j;

    S->unit = ci->unit;
    S->cls  = cd;
    check_c_name(S, cd->name, cd->line, cd->column);

    for (i = 0; i < cd->nmembers; i++)
    {
        const Member* m = cd->members[i];
        const char*   name = m->kind == MEM_FIELD ? m->field->name
                           : (m->func->kind == FK_METHOD ? m->func->name : NULL);

        if (name != NULL)
        {
            if (m->kind == MEM_FUNC)
            {
                check_c_name(S, name, m->func->line, m->func->column);
            }
            for (j = 0; j < i; j++)
            {
                const Member* o = cd->members[j];
                const char*   oname = o->kind == MEM_FIELD ? o->field->name
                                    : (o->func->kind == FK_METHOD ? o->func->name : NULL);
                if (oname != NULL && strcmp(name, oname) == 0)
                {
                    int line = m->kind == MEM_FIELD ? m->field->line : m->func->line;
                    int col  = m->kind == MEM_FIELD ? m->field->column : m->func->column;
                    errorf(S, line, col, "'%s' is already declared in class '%s' "
                                         "(methods cannot be overloaded)", name, cd->name);
                    break;
                }
            }
        }
        if (m->kind == MEM_FIELD)
        {
            check_var_decl(S, m->field, VC_FIELD);
        }
        else
        {
            check_signature(S, m->func);
        }
    }

    for (i = 0; i < cd->nctors; i++)
    {
        for (j = 0; j < i; j++)
        {
            if (same_signature(cd->ctors[i], cd->ctors[j]))
            {
                errorf(S, cd->ctors[i]->line, cd->ctors[i]->column,
                       "class '%s' already has a constructor with these parameters", cd->name);
                break;
            }
        }
    }
    S->cls = NULL;
}

static void check_main(Sema* S)
{
    GlobalSym* g = find_global(S, "main");
    FuncDecl*  f;
    int        ok;

    if (g == NULL || g->func == NULL || g->func->kind != FK_FUNCTION)
    {
        return;
    }
    f = g->func;
    S->unit = g->unit;
    ok = f->ret != NULL && f->ret->pointers == 0 && canon(f->ret->base) == BT_INT32;
    if (!ok)
    {
        errorf(S, f->line, f->column, "'main' must return int");
    }
    ok = f->nparams == 0 ||
         (f->nparams == 2 &&
          is_intT(f->params[0]->type) && canon(f->params[0]->type->base) == BT_INT32 &&
          f->params[1]->type->base == BT_CHAR &&
          f->params[1]->type->pointers + (f->params[1]->is_array ? 1 : 0) == 2);
    if (!ok)
    {
        errorf(S, f->line, f->column,
               "'main' must be 'int main()' or 'int main(int argc, char* argv[])'");
    }
}

/* ======================================================================
   Interrupt handlers: what may run inside them
   ======================================================================
   Everything reachable from an 'interrupt' function through calls (functions, methods,
   constructors, destructors) runs in interrupt context. There it is an error to
     - use 'new' or 'delete' (the heap is not safe to use from an interrupt), and
     - modify a global variable that is not 'volatile' (the main program could keep
       using a stale copy and never notice the change).
   Calls into extern C functions cannot be followed. */

typedef struct IsrWalk
{
    Sema*     S;
    FuncDecl* cur;           /* function being examined */
    PtrList*  queue;         /* functions waiting to be examined */
} IsrWalk;

static Unit* unit_of_func(Sema* S, const FuncDecl* f)
{
    if (f->owner != NULL)
    {
        ClassInfo* ci = find_class(S, f->owner->name);
        return ci != NULL ? ci->unit : NULL;
    }
    else
    {
        GlobalSym* g = find_global(S, f->name);
        return g != NULL ? g->unit : NULL;
    }
}

static void isr_enqueue(IsrWalk* w, FuncDecl* f)
{
    if (f == NULL || f->body == NULL || f->isr_reachable)
    {
        return;
    }
    f->isr_reachable = 1;
    f->isr_root      = w->cur->isr_root;
    ptrlist_push(w->S->arena, w->queue, f);
}

/* creating (or deleting) an object runs its constructor and destructor, and those of embedded objects */
static void isr_object_edges(IsrWalk* w, ClassDecl* cd, FuncDecl* ctor)
{
    int i;
    isr_enqueue(w, ctor);
    isr_enqueue(w, cd->dtor);
    for (i = 0; i < cd->nmembers; i++)
    {
        const Member* m = cd->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && m->field->cls != NULL)
        {
            isr_object_edges(w, m->field->cls, m->field->ctor);
        }
    }
}

/* The global variable that an assignment (or ++/--) to 'target' modifies: x, x.f, x[i], x.f[i] ...
   NULL if it is not a plain global (a local, a field through a pointer, a register, an object). */
static const Expr* global_write_root(const Expr* target)
{
    const Expr* r = target;

    for (;;)
    {
        if (r->kind == EX_MEMBER && !r->via_pointer)
        {
            r = r->a;
        }
        else if (r->kind == EX_INDEX && r->a->sem_type != NULL && r->a->sem_type->is_array_value)
        {
            r = r->a;
        }
        else
        {
            break;
        }
    }
    if (r->kind == EX_IDENT && r->sym == SYM_GLOBAL && r->var != NULL && r->var->at_address == NULL &&
        !r->var->is_object)
    {
        return r;
    }
    return NULL;
}

/* A write in interrupt context: the variable is shared with the main program, so it must be
   volatile, and the main program's own accesses are checked later (check_shared_access). */
static void isr_check_write(IsrWalk* w, const Expr* target)
{
    const Expr* r = global_write_root(target);

    if (r == NULL)
    {
        return;
    }
    if (r->var->isr_writer == NULL)
    {
        r->var->isr_shared = 1;
        r->var->isr_writer = w->cur->isr_root;
    }
    if (!r->var->type->is_volatile)
    {
        errorf(w->S, target->line, target->column,
               "'%s' is modified in code that runs in interrupt handler '%s', so it must be 'volatile' "
               "(otherwise the main program may never see the change)", r->var->name, w->cur->isr_root->name);
    }
}

static void isr_expr(IsrWalk* w, Expr* e)
{
    int i;

    if (e == NULL)
    {
        return;
    }
    isr_expr(w, e->a);
    isr_expr(w, e->b);
    isr_expr(w, e->c);
    for (i = 0; i < e->nargs; i++)
    {
        isr_expr(w, e->args[i]);
    }

    switch (e->kind)
    {
    case EX_CALL:
        isr_enqueue(w, e->func);
        break;
    case EX_NEW:
        errorf(w->S, e->line, e->column, "'new' cannot be used in code that runs in interrupt handler '%s' "
                                         "(using the heap from an interrupt is unsafe)", w->cur->isr_root->name);
        if (e->owner != NULL)
        {
            isr_object_edges(w, e->owner, e->func);
        }
        break;
    case EX_ASSIGN:
    case EX_POSTFIX:
        isr_check_write(w, e->a);
        break;
    case EX_UNARY:
        if (e->op == TOK_P_PLUSPLUS || e->op == TOK_P_MINUSMINUS)
        {
            isr_check_write(w, e->a);
        }
        break;
    default:
        break;
    }
}

static void isr_stmt(IsrWalk* w, Stmt* s)
{
    int i, j;

    if (s == NULL)
    {
        return;
    }
    isr_expr(w, s->expr);
    isr_expr(w, s->step);
    isr_stmt(w, s->body);
    isr_stmt(w, s->else_body);
    isr_stmt(w, s->init);
    for (i = 0; i < s->nstmts; i++)
    {
        isr_stmt(w, s->stmts[i]);
    }
    for (i = 0; i < s->nsections; i++)
    {
        for (j = 0; j < s->sections[i]->nlabels; j++)
        {
            isr_expr(w, s->sections[i]->labels[j]);
        }
        for (j = 0; j < s->sections[i]->nstmts; j++)
        {
            isr_stmt(w, s->sections[i]->stmts[j]);
        }
    }
    if (s->var != NULL)
    {
        VarDecl* v = s->var;
        isr_expr(w, v->array_size);
        isr_expr(w, v->init);
        for (i = 0; i < v->ninit; i++)
        {
            isr_expr(w, v->init_list[i]);
        }
        for (i = 0; i < v->nctor_args; i++)
        {
            isr_expr(w, v->ctor_args[i]);
        }
        if (v->is_object && v->cls != NULL)
        {
            isr_object_edges(w, v->cls, v->ctor);
        }
    }
    if (s->kind == ST_DELETE)
    {
        errorf(w->S, s->line, s->column, "'delete' cannot be used in code that runs in interrupt handler '%s' "
                                         "(using the heap from an interrupt is unsafe)", w->cur->isr_root->name);
        if (s->expr != NULL && s->expr->sem_type != NULL && s->expr->sem_type->base == BT_CLASS)
        {
            ClassInfo* ci = find_class(w->S, s->expr->sem_type->class_name);
            if (ci != NULL)
            {
                isr_object_edges(w, ci->decl, NULL);
            }
        }
    }
}

static void check_interrupts(Sema* S, Unit** units, int nunits)
{
    PtrList  queue = { NULL, 0, 0 };
    IsrWalk  w;
    int      head = 0;
    int      ui, ii;

    w.S     = S;
    w.queue = &queue;
    w.cur   = NULL;

    for (ui = 0; ui < nunits; ui++)
    {
        for (ii = 0; ii < units[ui]->nitems; ii++)
        {
            FuncDecl* f = units[ui]->items[ii]->func;
            if (units[ui]->items[ii]->kind == TOP_FUNC && f->is_interrupt && f->body != NULL)
            {
                GlobalSym* g = find_global(S, f->name);
                if (g != NULL && g->func == f)
                {
                    f->isr_reachable = 1;
                    f->isr_root      = f;
                    ptrlist_push(S->arena, &queue, f);
                }
            }
        }
    }

    while (head < queue.count)
    {
        FuncDecl* f = (FuncDecl*)queue.items[head++];
        w.cur   = f;
        S->unit = unit_of_func(S, f);
        S->cls  = f->owner;
        isr_stmt(&w, f->body);
    }
    S->cls = NULL;
}

/* ======================================================================
   Shared variables: access from the main program
   ======================================================================
   A global that an interrupt handler modifies is shared. In code that does NOT run in a handler,
   an access outside a 'critical' block can go wrong in two ways:
     - read-modify-write ('x++', 'x += 2', 'x = x + 1'): the interrupt can change x between
       the read and the write, and that change is lost;
     - an access wider than the processor handles in one step (atomic_size, e.g. a uint64 on a
       32-bit chip): the interrupt can change the value half-way through the read or write.
   A single read or write of a word-sized variable is fine. Code that is reachable from a handler
   is assumed to run in interrupt context, where nothing can interrupt it (no nesting). */

typedef struct RaceWalk
{
    Sema* S;
    int   depth;             /* how many 'critical' blocks we are inside */
} RaceWalk;

static long type_bytes(const Sema* S, const TypeRef* t)
{
    if (t->pointers > 0)
    {
        return S->cfg->pointer_size;
    }
    switch (canon(t->base))
    {
    case BT_BOOL: case BT_INT8: case BT_UINT8:   return 1;
    case BT_INT16: case BT_UINT16:               return 2;
    case BT_INT64: case BT_UINT64:               return 8;
    case BT_FLOAT:                               return S->cfg->float_double ? 8 : 4;
    default:                                     return 4;
    }
}

static int expr_mentions(const Expr* e, const VarDecl* v)
{
    int i;
    if (e == NULL)
    {
        return 0;
    }
    if (e->kind == EX_IDENT && e->sym == SYM_GLOBAL && e->var == v)
    {
        return 1;
    }
    if (expr_mentions(e->a, v) || expr_mentions(e->b, v) || expr_mentions(e->c, v))
    {
        return 1;
    }
    for (i = 0; i < e->nargs; i++)
    {
        if (expr_mentions(e->args[i], v))
        {
            return 1;
        }
    }
    return 0;
}

static void race_rmw(RaceWalk* w, const Expr* at, const Expr* target, const Expr* value)
{
    const Expr* r = global_write_root(target);

    if (w->depth > 0 || r == NULL || !r->var->isr_shared)
    {
        return;
    }
    if (type_bytes(w->S, r->var->type) > w->S->cfg->atomic_size)
    {
        return;                              /* reported as a too-wide access */
    }
    if (value == NULL || expr_mentions(value, r->var))
    {
        errorf(w->S, at->line, at->column,
               "'%s' is also modified by interrupt handler '%s', so this read-modify-write must be inside a "
               "'critical' block (the interrupt could change it between the read and the write)",
               r->var->name, r->var->isr_writer->name);
    }
}

static void race_expr(RaceWalk* w, Expr* e)
{
    int i;

    if (e == NULL)
    {
        return;
    }
    race_expr(w, e->a);
    race_expr(w, e->b);
    race_expr(w, e->c);
    for (i = 0; i < e->nargs; i++)
    {
        race_expr(w, e->args[i]);
    }

    switch (e->kind)
    {
    case EX_IDENT:
        if (w->depth == 0 && e->sym == SYM_GLOBAL && e->var != NULL && e->var->isr_shared &&
            type_bytes(w->S, e->var->type) > w->S->cfg->atomic_size)
        {
            errorf(w->S, e->line, e->column,
                   "'%s' is %ld bytes, wider than the %d bytes the processor handles in one step, and interrupt "
                   "handler '%s' also modifies it: access it inside a 'critical' block (the handler could change "
                   "it half-way through)", e->var->name, type_bytes(w->S, e->var->type), w->S->cfg->atomic_size,
                   e->var->isr_writer->name);
        }
        break;
    case EX_ASSIGN:
        race_rmw(w, e, e->a, e->op == TOK_P_ASSIGN ? e->b : NULL);
        break;
    case EX_POSTFIX:
        race_rmw(w, e, e->a, NULL);
        break;
    case EX_UNARY:
        if (e->op == TOK_P_PLUSPLUS || e->op == TOK_P_MINUSMINUS)
        {
            race_rmw(w, e, e->a, NULL);
        }
        break;
    default:
        break;
    }
}

static void race_stmt(RaceWalk* w, Stmt* s)
{
    int i, j;

    if (s == NULL)
    {
        return;
    }
    if (s->kind == ST_CRITICAL)
    {
        w->depth++;
        race_stmt(w, s->body);
        w->depth--;
        return;
    }
    race_expr(w, s->expr);
    race_expr(w, s->step);
    race_stmt(w, s->body);
    race_stmt(w, s->else_body);
    race_stmt(w, s->init);
    for (i = 0; i < s->nstmts; i++)
    {
        race_stmt(w, s->stmts[i]);
    }
    for (i = 0; i < s->nsections; i++)
    {
        for (j = 0; j < s->sections[i]->nlabels; j++)
        {
            race_expr(w, s->sections[i]->labels[j]);
        }
        for (j = 0; j < s->sections[i]->nstmts; j++)
        {
            race_stmt(w, s->sections[i]->stmts[j]);
        }
    }
    if (s->var != NULL)
    {
        VarDecl* v = s->var;
        race_expr(w, v->array_size);
        race_expr(w, v->init);
        for (i = 0; i < v->ninit; i++)
        {
            race_expr(w, v->init_list[i]);
        }
        for (i = 0; i < v->nctor_args; i++)
        {
            race_expr(w, v->ctor_args[i]);
        }
    }
}

static void race_function(Sema* S, FuncDecl* f)
{
    RaceWalk w;

    if (f->body == NULL || f->isr_reachable)
    {
        return;
    }
    w.S     = S;
    w.depth = 0;
    S->unit = unit_of_func(S, f);
    S->cls  = f->owner;
    race_stmt(&w, f->body);
    S->cls = NULL;
}

static void check_shared_access(Sema* S, Unit** units, int nunits)
{
    int ui, ii, i;

    for (ui = 0; ui < nunits; ui++)
    {
        for (ii = 0; ii < units[ui]->nitems; ii++)
        {
            TopItem* it = units[ui]->items[ii];
            if (it->kind == TOP_FUNC && it->func->kind == FK_FUNCTION)
            {
                GlobalSym* g = find_global(S, it->func->name);
                if (g != NULL && g->func == it->func)
                {
                    race_function(S, it->func);
                }
            }
            else if (it->kind == TOP_CLASS)
            {
                ClassInfo* ci = find_class(S, it->cls->name);
                if (ci != NULL && ci->decl == it->cls)
                {
                    for (i = 0; i < it->cls->nmembers; i++)
                    {
                        if (it->cls->members[i]->kind == MEM_FUNC)
                        {
                            race_function(S, it->cls->members[i]->func);
                        }
                    }
                }
            }
        }
    }
}

int sema_check(Session* sess, Unit** units, int nunits, const MicaConfig* cfg)
{
    Sema       S;
    MicaConfig defaults;
    int        before = sess->error_count;
    int        ui, ii, i;

    if (cfg == NULL)
    {
        config_defaults(&defaults);
        cfg = &defaults;
    }
    memset(&S, 0, sizeof S);
    S.cfg   = cfg;
    S.sess  = sess;
    S.arena = &sess->arena;

    /* 1. register classes and global names */
    for (ui = 0; ui < nunits; ui++)
    {
        S.unit = units[ui];
        for (ii = 0; ii < units[ui]->nitems; ii++)
        {
            TopItem* it = units[ui]->items[ii];

            if (it->kind == TOP_CLASS)
            {
                ClassDecl* cd = it->cls;
                ClassInfo* ci;
                PtrList    ctors = { NULL, 0, 0 };

                if (find_class(&S, cd->name) != NULL)
                {
                    continue;        /* duplicate; already reported while scanning */
                }
                ci = (ClassInfo*)arena_alloc(S.arena, sizeof(ClassInfo));
                ci->decl = cd;
                ci->unit = units[ui];
                ptrlist_push(S.arena, &S.classes, ci);

                for (i = 0; i < cd->nmembers; i++)
                {
                    Member* m = cd->members[i];
                    if (m->kind == MEM_FIELD)
                    {
                        m->field->owner = cd;
                    }
                    else
                    {
                        m->func->owner = cd;
                        if (m->func->kind == FK_CTOR)
                        {
                            ptrlist_push(S.arena, &ctors, m->func);
                        }
                        else if (m->func->kind == FK_DTOR)
                        {
                            if (cd->dtor != NULL)
                            {
                                errorf(&S, m->func->line, m->func->column,
                                       "class '%s' has more than one destructor", cd->name);
                            }
                            else
                            {
                                cd->dtor = m->func;
                            }
                        }
                    }
                }
                cd->ctors  = (FuncDecl**)ctors.items;
                cd->nctors = ctors.count;
            }
            else if (it->kind == TOP_FUNC)
            {
                register_global(&S, it->func->name, NULL, it->func, it->func->line, it->func->column);
            }
            else
            {
                register_global(&S, it->var->name, it->var, NULL, it->var->line, it->var->column);
            }
        }
    }

    /* 2. class declarations: members, signatures, field constructors */
    for (i = 0; i < S.classes.count; i++)
    {
        check_class_declaration(&S, (ClassInfo*)S.classes.items[i]);
    }
    for (i = 0; i < S.classes.count; i++)
    {
        ClassInfo* ci = (ClassInfo*)S.classes.items[i];
        if (ci->state == 0)
        {
            visit_class(&S, ci);
        }
    }

    /* 3. global declarations */
    for (ui = 0; ui < nunits; ui++)
    {
        S.unit = units[ui];
        for (ii = 0; ii < units[ui]->nitems; ii++)
        {
            TopItem*   it = units[ui]->items[ii];
            GlobalSym* g;

            if (it->kind == TOP_FUNC)
            {
                g = find_global(&S, it->func->name);
                if (g != NULL && g->func == it->func)
                {
                    check_signature(&S, it->func);
                }
            }
            else if (it->kind == TOP_VAR)
            {
                g = find_global(&S, it->var->name);
                if (g != NULL && g->var == it->var)
                {
                    S.nlocals = 0;
                    S.nmarks  = 0;
                    check_var_decl(&S, it->var, VC_GLOBAL);
                }
            }
        }
    }

    /* 4. function and method bodies */
    for (ui = 0; ui < nunits; ui++)
    {
        S.unit = units[ui];
        for (ii = 0; ii < units[ui]->nitems; ii++)
        {
            TopItem* it = units[ui]->items[ii];

            if (it->kind == TOP_CLASS)
            {
                ClassInfo* ci = find_class(&S, it->cls->name);
                if (ci != NULL && ci->decl == it->cls)
                {
                    for (i = 0; i < it->cls->nmembers; i++)
                    {
                        const Member* m = it->cls->members[i];
                        if (m->kind == MEM_FUNC)
                        {
                            check_function(&S, m->func, it->cls);
                        }
                    }
                }
            }
            else if (it->kind == TOP_FUNC && it->func->kind == FK_FUNCTION)
            {
                GlobalSym* g = find_global(&S, it->func->name);
                if (g != NULL && g->func == it->func)
                {
                    check_function(&S, it->func, NULL);
                }
            }
        }
    }

    check_main(&S);
    check_interrupts(&S, units, nunits);
    check_shared_access(&S, units, nunits);

    free(S.locals);
    free(S.marks);
    return sess->error_count - before;
}

int sema_terminates(const Stmt* s)
{
    return terminates(s);
}
