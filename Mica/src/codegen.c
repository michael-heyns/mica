/* codegen.c - C code generation. See codegen.h and DESIGN.md.

   Naming in the generated C:
     class Foo               struct Foo_T, typedef Foo
     constructor             Foo_Construct   (overloaded: Foo_Construct_int_charP)
     destructor              Foo_Destruct
     method Bar              Foo_Bar(Foo* self, ...)
     'new Foo(args)'         Foo_New(args)       'delete p'  ->  Foo_Delete(p)
   Objects are constructed in place; destructors are called automatically when
   a scope ends and before return/break/continue that leave it. */
#include "codegen.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "sema.h"

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir((p), 0777)
#endif

/* ======================================================================
   Small utilities
   ====================================================================== */

static void* xrealloc(void* p, size_t n)
{
    void* r = realloc(p, n);
    if (r == NULL)
    {
        fprintf(stderr, "mica: fatal: out of memory\n");
        exit(3);
    }
    return r;
}

static char* xstrdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char*  r = (char*)xrealloc(NULL, n);
    memcpy(r, s, n);
    return r;
}

static void* grow(void* p, int* cap, int count, size_t elem)
{
    if (count >= *cap)
    {
        *cap = *cap == 0 ? 16 : *cap * 2;
        return xrealloc(p, (size_t)*cap * elem);
    }
    return p;
}

/* Absolute path with forward slashes, for #line directives. */
static char* absolute_path(const char* path)
{
    char* r;
    char* p;
#ifdef _WIN32
    r = _fullpath(NULL, path, 0);
    if (r == NULL)
    {
        return xstrdup(path);
    }
#else
    r = xstrdup(path);
#endif
    for (p = r; *p != '\0'; p++)
    {
        if (*p == '\\')
        {
            *p = '/';
        }
    }
    return r;
}

typedef struct StrBuf
{
    char*  data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_putn(StrBuf* b, const char* s, size_t n)
{
    if (b->len + n + 1 > b->cap)
    {
        size_t nc = b->cap != 0 ? b->cap : 256;
        while (nc < b->len + n + 1)
        {
            nc *= 2;
        }
        b->data = (char*)xrealloc(b->data, nc);
        b->cap  = nc;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

/* Inserts s at byte offset pos. */
static void sb_insert(StrBuf* b, size_t pos, const char* s)
{
    size_t n = strlen(s);
    size_t old_len;

    sb_putn(b, s, n);                         /* makes room (appends a copy at the end) */
    old_len = b->len - n;
    if (pos > old_len)
    {
        pos = old_len;
    }
    memmove(b->data + pos + n, b->data + pos, old_len - pos);
    memcpy(b->data + pos, s, n);
}

static void sb_puts(StrBuf* b, const char* s) { sb_putn(b, s, strlen(s)); }
static void sb_putc(StrBuf* b, char c)        { sb_putn(b, &c, 1); }
static const char* sb_str(const StrBuf* b)    { return b->data != NULL ? b->data : ""; }
static void sb_free(StrBuf* b)
{
    free(b->data);
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
}

static void sb_vprintf(StrBuf* b, const char* fmt, va_list ap)
{
    va_list copy;
    int     n;
    char*   tmp;

    va_copy(copy, ap);
    n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0)
    {
        return;
    }
    tmp = (char*)xrealloc(NULL, (size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, ap);
    sb_putn(b, tmp, (size_t)n);
    free(tmp);
}

static void sb_printf(StrBuf* b, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sb_vprintf(b, fmt, ap);
    va_end(ap);
}

typedef struct StrSet
{
    char** items;
    int    count;
    int    cap;
} StrSet;

static void set_add(StrSet* s, const char* str)
{
    int i;
    for (i = 0; i < s->count; i++)
    {
        if (strcmp(s->items[i], str) == 0)
        {
            return;
        }
    }
    s->items = (char**)grow(s->items, &s->cap, s->count, sizeof(char*));
    s->items[s->count++] = xstrdup(str);
}

static void set_free(StrSet* s)
{
    int i;
    for (i = 0; i < s->count; i++)
    {
        free(s->items[i]);
    }
    free(s->items);
    s->items = NULL;
    s->count = 0;
    s->cap   = 0;
}

/* A file being generated, plus what it depends on. */
typedef struct Out
{
    StrBuf sb;
    StrSet classes;     /* classes referenced -> "Class.h" */
    StrSet units;       /* other source units referenced -> "unit.h" */
    StrSet sys;         /* system headers needed by extern functions */
    int    uses_critical;   /* contains 'critical' blocks: needs M_CRITICAL_ENTER/EXIT */
} Out;

static void out_free(Out* o)
{
    sb_free(&o->sb);
    set_free(&o->classes);
    set_free(&o->units);
    set_free(&o->sys);
}

/* ======================================================================
   Generator state
   ====================================================================== */

typedef struct ClassGen
{
    ClassDecl* decl;
    Unit*      unit;
    int        destruct;       /* -1 unknown, else cached needs_destruct */
    long       size;           /* estimated size in bytes (valid if size_known) */
    int        align;
    int        size_known;
    int        used_local;     /* objects of this class are declared as local variables */
    int        used_global;    /* ... or as global variables */
} ClassGen;

typedef struct UnitGen
{
    Unit* unit;
    char* cname;               /* output base name */
    int   has_code;
    int   has_header;
    int   init_globals;        /* has global objects: <name>_InitGlobals() exists */
    int   done_globals;        /* ... and some need cleanup: <name>_DoneGlobals() exists */
} UnitGen;

typedef struct DeclUnit
{
    const void* decl;
    int         unit;
} DeclUnit;

typedef struct NewUse
{
    ClassDecl* cls;
    FuncDecl*  ctor;           /* NULL = implicit default constructor */
} NewUse;

typedef struct OutFile
{
    char* name;
    char* content;
} OutFile;

typedef struct Cleanup
{
    char* stmt;                /* the C statement that cleans up, e.g. "Foo_Destruct(&a);" */
} Cleanup;

typedef struct CScope
{
    int first;                 /* index of its first cleanup */
    int barrier;               /* 0 none, 1 loop body, 2 switch */
} CScope;

typedef struct Gen
{
    Session*   sess;
    Unit**     units;
    int        nunits;
    const char* outdir;
    const MicaConfig* cfg;
    int        errors;
    int        line_directives;     /* write #line so C diagnostics point at the .mica source */
    char*      src_path;            /* absolute path of the .mica file being generated */

    ClassGen*  classes;  int nclasses,  capclasses;
    UnitGen*   ugen;
    DeclUnit*  dmap;     int ndmap,     capdmap;
    NewUse*    news;     int nnews,     capnews;
    ClassDecl** dels;    int ndels,     capdels;
    OutFile*   files;    int nfiles,    capfiles;

    /* emission state */
    Out*        out;
    int         indent;
    int         cur_unit;
    const char* own_class;       /* class whose files are being written, or NULL */
    FuncDecl*   cur_func;
    ClassDecl*  cur_cls;
    int         in_main_sig;
    int         critical_depth;             /* nesting of 'critical' blocks being emitted */
    int         used_self;                  /* the current function body mentions 'self' */
    const Param** uparams; int nuparams, capuparams;   /* parameters the body uses */
    Cleanup*    cleanups; int ncleanups, capcleanups;
    CScope*     scopes;   int nscopes,   capscopes;
} Gen;

static void gen_error(Gen* G, const char* file, int line, int col, const char* fmt, ...)
{
    va_list ap;
    char    msg[512];

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s(%d,%d): error: %s\n", file, line, col, msg);
    G->errors++;
}

static ClassGen* cg_by_name(Gen* G, const char* name)
{
    int i;
    for (i = 0; i < G->nclasses; i++)
    {
        if (strcmp(G->classes[i].decl->name, name) == 0)
        {
            return &G->classes[i];
        }
    }
    return NULL;
}

static ClassGen* cg_by_decl(Gen* G, const ClassDecl* cd)
{
    return cg_by_name(G, cd->name);
}

static int unit_of_decl(const Gen* G, const void* decl)
{
    int i;
    for (i = 0; i < G->ndmap; i++)
    {
        if (G->dmap[i].decl == decl)
        {
            return G->dmap[i].unit;
        }
    }
    return -1;
}

/* ======================================================================
   Class size estimate: decides which objects live on the stack / in static
   memory and which are allocated from the heap (stack_object_limit and
   global_object_limit in mica.cfg). It is an estimate (natural alignment,
   pointer_size from the config); for classes judged small the generated C
   contains a compile-time check, so a wrong estimate stops the build.
   ====================================================================== */

static void scalar_size(const Gen* G, const TypeRef* t, long* size, int* align)
{
    long s;
    if (t->pointers > 0)
    {
        s = G->cfg->pointer_size;
    }
    else
    {
        switch (t->base)
        {
        case BT_BOOL: case BT_CHAR: case BT_INT8: case BT_UINT8:   s = 1; break;
        case BT_INT16: case BT_UINT16:                              s = 2; break;
        case BT_INT64: case BT_UINT64:                              s = 8; break;
        case BT_FLOAT:                                              s = G->cfg->float_double ? 8 : 4; break;
        default:                                                    s = 4; break;
        }
    }
    *size  = s;
    *align = (int)(s > 8 ? 8 : s);
}

static void class_layout(Gen* G, ClassGen* cg)
{
    const ClassDecl* cd = cg->decl;
    long             off = 0;
    int              maxa = 1;
    int              fields = 0;
    int              i;

    if (cg->size_known)
    {
        return;
    }
    cg->size_known = 1;                     /* guards against a (checker-rejected) cycle */
    for (i = 0; i < cd->nmembers; i++)
    {
        const VarDecl* v;
        long           sz = 1;
        int            al = 1;

        if (cd->members[i]->kind != MEM_FIELD)
        {
            continue;
        }
        v = cd->members[i]->field;
        fields = 1;
        if (v->is_object && v->cls != NULL)
        {
            ClassGen* fc = cg_by_decl(G, v->cls);
            if (fc != NULL)
            {
                class_layout(G, fc);
                sz = fc->size;
                al = fc->align;
            }
        }
        else
        {
            scalar_size(G, v->type, &sz, &al);
        }
        if (v->is_array)
        {
            sz *= (v->array_len > 0 ? (long)v->array_len : 1);
        }
        off = (off + al - 1) / al * al;
        off += sz;
        if (al > maxa)
        {
            maxa = al;
        }
    }
    if (!fields)
    {
        off = 1;                            /* the generator adds a dummy byte */
    }
    cg->size  = (off + maxa - 1) / maxa * maxa;
    cg->align = maxa;
}

static long class_size(Gen* G, const ClassDecl* cd)
{
    ClassGen* cg = cg_by_decl(G, cd);
    if (cg == NULL)
    {
        return 0;
    }
    class_layout(G, cg);
    return cg->size;
}

/* Local objects of this class are allocated from the heap. */
static int is_big_stack(Gen* G, const ClassDecl* cd)
{
    return G->cfg->stack_limit > 0 && class_size(G, cd) > G->cfg->stack_limit;
}

/* Global objects of this class are allocated from the heap at program start. */
static int is_big_global(Gen* G, const ClassDecl* cd)
{
    return G->cfg->global_limit > 0 && class_size(G, cd) > G->cfg->global_limit;
}

static long array_bytes(const Gen* G, const VarDecl* v)
{
    long sz = 1;
    int  al = 1;
    scalar_size(G, v->type, &sz, &al);
    return sz * (long)v->array_len;
}

/* A local (global = 0) or global (global = 1) array that is too big for the stack / static memory
   and is allocated from the heap instead. Constant tables stay where they are: they belong in
   read-only memory, and copying them into RAM would be the opposite of what is wanted. */
static int is_heap_array(const Gen* G, const VarDecl* v, int global)
{
    long limit = global ? G->cfg->global_limit : G->cfg->stack_limit;

    if (limit <= 0 || !v->is_array || v->is_object || v->array_len <= 0 || v->at_address != NULL)
    {
        return 0;                    /* (registers placed with 'at' have no storage at all) */
    }
    if (v->type->pointers == 0 && (v->type->is_const || v->type->base == BT_CLASS))
    {
        return 0;
    }
    return array_bytes(G, v) > limit;
}

static void note_heap_array(const Gen* G, const char* file, const VarDecl* v)
{
    if (G->cfg->verbose)
    {
        printf("  array %s (%s, line %d): about %ld bytes, allocated from the heap\n", v->name, file,
               v->line, array_bytes(G, v));
    }
}

/* ======================================================================
   Usage scan: which 'new' constructors and 'delete' classes are used
   ====================================================================== */

static void mark_new(Gen* G, ClassDecl* cls, FuncDecl* ctor)
{
    int i;
    for (i = 0; i < G->nnews; i++)
    {
        if (G->news[i].cls == cls && G->news[i].ctor == ctor)
        {
            return;
        }
    }
    G->news = (NewUse*)grow(G->news, &G->capnews, G->nnews, sizeof(NewUse));
    G->news[G->nnews].cls  = cls;
    G->news[G->nnews].ctor = ctor;
    G->nnews++;
}

static void mark_delete(Gen* G, ClassDecl* cls)
{
    int i;
    for (i = 0; i < G->ndels; i++)
    {
        if (G->dels[i] == cls)
        {
            return;
        }
    }
    G->dels = (ClassDecl**)grow(G->dels, &G->capdels, G->ndels, sizeof(ClassDecl*));
    G->dels[G->ndels++] = cls;
}

static void scan_expr(Gen* G, const Expr* e)
{
    int i;
    if (e == NULL)
    {
        return;
    }
    scan_expr(G, e->a);
    scan_expr(G, e->b);
    scan_expr(G, e->c);
    for (i = 0; i < e->nargs; i++)
    {
        scan_expr(G, e->args[i]);
    }
    if (e->kind == EX_NEW && e->owner != NULL)
    {
        mark_new(G, e->owner, e->func);
    }
}

static void scan_var(Gen* G, const VarDecl* v)
{
    int i;
    scan_expr(G, v->array_size);
    scan_expr(G, v->init);
    for (i = 0; i < v->ninit; i++)
    {
        scan_expr(G, v->init_list[i]);
    }
    for (i = 0; i < v->nctor_args; i++)
    {
        scan_expr(G, v->ctor_args[i]);
    }
}

static void scan_stmt(Gen* G, const Stmt* s)
{
    int i, j;
    if (s == NULL)
    {
        return;
    }
    scan_expr(G, s->expr);
    scan_expr(G, s->step);
    scan_stmt(G, s->body);
    scan_stmt(G, s->else_body);
    scan_stmt(G, s->init);
    if (s->var != NULL)
    {
        scan_var(G, s->var);
    }
    for (i = 0; i < s->nstmts; i++)
    {
        scan_stmt(G, s->stmts[i]);
    }
    for (i = 0; i < s->nsections; i++)
    {
        for (j = 0; j < s->sections[i]->nlabels; j++)
        {
            scan_expr(G, s->sections[i]->labels[j]);
        }
        for (j = 0; j < s->sections[i]->nstmts; j++)
        {
            scan_stmt(G, s->sections[i]->stmts[j]);
        }
    }
    if (s->kind == ST_VAR && s->var != NULL && s->var->is_object && s->var->cls != NULL)
    {
        ClassGen* lg = cg_by_decl(G, s->var->cls);
        if (lg != NULL)
        {
            lg->used_local = 1;
            if (is_big_stack(G, lg->decl))
            {
                mark_delete(G, lg->decl);          /* big locals are freed with Foo_Delete */
            }
        }
    }
    if (s->kind == ST_DELETE && s->expr != NULL && s->expr->sem_type != NULL &&
        s->expr->sem_type->base == BT_CLASS)
    {
        ClassGen* cg = cg_by_name(G, s->expr->sem_type->class_name);
        if (cg != NULL)
        {
            mark_delete(G, cg->decl);
        }
    }
}

/* ======================================================================
   Names and types
   ====================================================================== */

static const char* const kOrigNames[] =
{
    "void", "bool", "float", "char", "int", "int8", "uint8", "int16", "uint16",
    "int32", "uint32", "int64", "uint64"
};

static void use_class(Gen* G, const char* name)
{
    if (G->own_class == NULL || strcmp(G->own_class, name) != 0)
    {
        set_add(&G->out->classes, name);
    }
}

static void use_decl_unit(Gen* G, const void* decl)
{
    int u = unit_of_decl(G, decl);
    if (u >= 0 && (u != G->cur_unit || G->own_class != NULL) && G->ugen[u].has_header)
    {
        set_add(&G->out->units, G->ugen[u].cname);
    }
}

/* The C spelling of a Mica type, e.g. "const char*", "int32_t", "Vec*". */
static void put_ctype(Gen* G, StrBuf* sb, const TypeRef* t)
{
    int i;

    if (t->is_const)
    {
        sb_puts(sb, "const ");
    }
    if (t->is_volatile)
    {
        sb_puts(sb, "volatile ");
    }
    switch (t->base)
    {
    case BT_VOID:   sb_puts(sb, "void");     break;
    case BT_BOOL:   sb_puts(sb, "bool");     break;
    case BT_FLOAT:  sb_puts(sb, G->cfg->float_double ? "double" : "float"); break;
    case BT_CHAR:   sb_puts(sb, "char");     break;
    case BT_INT:
    case BT_INT32:  sb_puts(sb, G->in_main_sig ? "int" : "int32_t"); break;
    case BT_INT8:   sb_puts(sb, "int8_t");   break;
    case BT_UINT8:  sb_puts(sb, "uint8_t");  break;
    case BT_INT16:  sb_puts(sb, "int16_t");  break;
    case BT_UINT16: sb_puts(sb, "uint16_t"); break;
    case BT_UINT32: sb_puts(sb, "uint32_t"); break;
    case BT_INT64:  sb_puts(sb, "int64_t");  break;
    case BT_UINT64: sb_puts(sb, "uint64_t"); break;
    case BT_CLASS:
        use_class(G, t->class_name);
        sb_puts(sb, t->class_name);
        break;
    default:
        sb_puts(sb, "void");
        break;
    }
    for (i = 0; i < t->pointers; i++)
    {
        sb_putc(sb, '*');
    }
}

/* "type name", "type name[3]", "type name[]" */
static void put_decl(Gen* G, StrBuf* sb, const TypeRef* t, const char* name, int is_array, long long len)
{
    put_ctype(G, sb, t);
    sb_putc(sb, ' ');
    sb_puts(sb, name);
    if (is_array)
    {
        if (len > 0)
        {
            sb_printf(sb, "[%lld]", len);
        }
        else
        {
            sb_puts(sb, "[]");
        }
    }
}

/* Short type spelling used to tell overloaded constructors apart. */
static void put_type_token(StrBuf* sb, const TypeRef* t, int extra_pointers)
{
    int i;
    sb_puts(sb, t->base == BT_CLASS ? t->class_name : kOrigNames[t->base]);
    for (i = 0; i < t->pointers + extra_pointers; i++)
    {
        sb_putc(sb, 'P');
    }
}

/* Foo_Construct, or Foo_Construct_int_charP when Foo has several constructors */
static void put_ctor_name(StrBuf* sb, const ClassDecl* cd, const FuncDecl* ctor, const char* stem)
{
    int i;
    sb_printf(sb, "%s_%s", cd->name, stem);
    if (ctor != NULL && cd->nctors > 1)
    {
        for (i = 0; i < ctor->nparams; i++)
        {
            sb_putc(sb, '_');
            put_type_token(sb, ctor->params[i]->type, ctor->params[i]->is_array ? 1 : 0);
        }
    }
}

static int is_main_func(const FuncDecl* f)
{
    return f->kind == FK_FUNCTION && strcmp(f->name, "main") == 0;
}

/* Private functions, methods, constructors and destructors become 'static'. */
static int is_static_func(const FuncDecl* f)
{
    /* cg_export: a class of the same source file uses it, and classes live in their own C files */
    return f->access == ACC_PRIVATE && !is_main_func(f) && !f->cg_export;
}

/* a 'private' global that stays file-private in the C (not used by class code of the same file) */
static int var_is_private(const VarDecl* v)
{
    return v->access == ACC_PRIVATE && !v->cg_export;
}

static int needs_destruct(Gen* G, const ClassDecl* cd)
{
    ClassGen* cg = cg_by_decl(G, cd);
    int       i, result = 0;

    if (cg == NULL)
    {
        return 0;
    }
    if (cg->destruct >= 0)
    {
        return cg->destruct;
    }
    if (cd->dtor != NULL)
    {
        result = 1;
    }
    for (i = 0; i < cd->nmembers && !result; i++)
    {
        const Member* m = cd->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && m->field->cls != NULL &&
            needs_destruct(G, m->field->cls))
        {
            result = 1;
        }
    }
    cg->destruct = result;
    return result;
}

/* ======================================================================
   Line output and scopes
   ====================================================================== */

static void line(Gen* G, const char* fmt, ...)
{
    va_list ap;
    int     i;

    for (i = 0; i < G->indent; i++)
    {
        sb_puts(&G->out->sb, "    ");
    }
    va_start(ap, fmt);
    sb_vprintf(&G->out->sb, fmt, ap);
    va_end(ap);
    sb_putc(&G->out->sb, '\n');
}

/* "#line N "file.mica"" at the start of a line, so warnings, errors and
   debugger steps in the C refer to the Mica source. */
static void put_line_directive(Gen* G, int src_line)
{
    if (G->line_directives && src_line > 0 && G->src_path != NULL)
    {
        sb_printf(&G->out->sb, "#line %d \"%s\"\n", src_line, G->src_path);
    }
}

static void scope_push(Gen* G, int barrier)
{
    G->scopes = (CScope*)grow(G->scopes, &G->capscopes, G->nscopes, sizeof(CScope));
    G->scopes[G->nscopes].first   = G->ncleanups;
    G->scopes[G->nscopes].barrier = barrier;
    G->nscopes++;
}

/* Registers a statement to run when the current scope ends (and before any
   return / break / continue that leaves it), e.g. "Foo_Destruct(&a);". */
static void add_cleanup(Gen* G, const char* stmt)
{
    G->cleanups = (Cleanup*)grow(G->cleanups, &G->capcleanups, G->ncleanups, sizeof(Cleanup));
    G->cleanups[G->ncleanups].stmt = xstrdup(stmt);
    G->ncleanups++;
}

/* The cleanup statements of scope si, newest first. */
static void emit_scope_cleanups(Gen* G, int si)
{
    int end = (si + 1 < G->nscopes) ? G->scopes[si + 1].first : G->ncleanups;
    int i;
    for (i = end - 1; i >= G->scopes[si].first; i--)
    {
        line(G, "%s", G->cleanups[i].stmt);
    }
}

/* Emits the cleanups of every scope from the innermost down to 'low'
   (for return / break / continue); nothing is popped. */
static void unwind_to(Gen* G, int low)
{
    int si;
    for (si = G->nscopes - 1; si >= low; si--)
    {
        emit_scope_cleanups(G, si);
    }
}

static void scope_pop(Gen* G, int emit)
{
    int first = G->scopes[G->nscopes - 1].first;
    int i;

    if (emit)
    {
        emit_scope_cleanups(G, G->nscopes - 1);
    }
    for (i = first; i < G->ncleanups; i++)
    {
        free(G->cleanups[i].stmt);
    }
    G->ncleanups = first;
    G->nscopes--;
}

/* nearest enclosing barrier scope (any, or only loops); -1 if none */
static int find_barrier(const Gen* G, int loop_only)
{
    int si;
    for (si = G->nscopes - 1; si >= 0; si--)
    {
        int b = G->scopes[si].barrier;
        if (b != 0 && (!loop_only || b == 1))
        {
            return si;
        }
    }
    return -1;
}

/* ======================================================================
   Expressions
   ====================================================================== */

static void ex(Gen* G, StrBuf* sb, const Expr* e, int min_prec);

static int cg_is_int(const TypeRef* t)
{
    return t != NULL && t->pointers == 0 && t->base >= BT_CHAR && t->base <= BT_UINT64;
}

/* integers narrower than 32 bits: C promotes them to int, so 'x += y' on them
   makes some compilers warn about the conversion back */
static int cg_is_narrow_int(const TypeRef* t)
{
    return cg_is_int(t) && (t->base == BT_CHAR || t->base == BT_INT8 || t->base == BT_UINT8 ||
                            t->base == BT_INT16 || t->base == BT_UINT16);
}

/* Mica converts integers to float without a cast; C compilers warn, so the
   generated code says it explicitly. */
static void ex_to(Gen* G, StrBuf* sb, const TypeRef* target, const Expr* e, int min_prec)
{
    int cast = target != NULL && target->pointers == 0 && target->base == BT_FLOAT &&
               cg_is_int(e->sem_type) && !e->has_const;
    if (cast)
    {
        if (min_prec > 14)
        {
            sb_putc(sb, '(');
        }
        sb_puts(sb, G->cfg->float_double ? "(double)" : "(float)");
        ex(G, sb, e, 14);
        if (min_prec > 14)
        {
            sb_putc(sb, ')');
        }
    }
    else
    {
        ex(G, sb, e, min_prec);
    }
}

/* argument i of a call to f */
static void ex_arg(Gen* G, StrBuf* sb, const FuncDecl* f, int i, const Expr* arg)
{
    const TypeRef* target = NULL;
    if (f != NULL && i < f->nparams && !f->params[i]->is_array)
    {
        target = f->params[i]->type;
    }
    ex_to(G, sb, target, arg, 2);
}

/* An object variable whose class is over the size limit is a pointer in the C
   (allocated from the heap), although Mica code uses it like a plain object. */
static int is_heap_ident(Gen* G, const Expr* e)
{
    if (e->kind != EX_IDENT || e->var == NULL || !e->var->is_object || e->var->cls == NULL ||
        e->var->at_address != NULL)
    {
        return 0;
    }
    if (e->sym == SYM_LOCAL)
    {
        return is_big_stack(G, e->var->cls);
    }
    if (e->sym == SYM_GLOBAL)
    {
        return is_big_global(G, e->var->cls);
    }
    return 0;
}

/* the name of a heap object variable, i.e. the pointer itself */
static void put_heap_name(Gen* G, StrBuf* sb, const Expr* e)
{
    if (e->sym == SYM_GLOBAL)
    {
        use_decl_unit(G, e->var);
    }
    sb_puts(sb, e->text);
}

/* no calls, assignments or ++/-- inside: safe to write twice */
static int is_pure_expr(const Expr* e)
{
    switch (e->kind)
    {
    case EX_IDENT: case EX_INT: case EX_CHAR: case EX_THIS:
        return 1;
    case EX_MEMBER:
        return is_pure_expr(e->a);
    case EX_INDEX: case EX_BINARY:
        return is_pure_expr(e->a) && is_pure_expr(e->b);
    case EX_UNARY:
        return e->op != TOK_P_PLUSPLUS && e->op != TOK_P_MINUSMINUS && is_pure_expr(e->a);
    default:
        return 0;
    }
}

static int c_binary_prec(TokenKind op)
{
    switch (op)
    {
    case TOK_P_STAR: case TOK_P_SLASH: case TOK_P_PERCENT:        return 13;
    case TOK_P_PLUS: case TOK_P_MINUS:                            return 12;
    case TOK_P_SHL: case TOK_P_SHR:                               return 11;
    case TOK_P_LT: case TOK_P_GT: case TOK_P_LE: case TOK_P_GE:   return 10;
    case TOK_P_EQ: case TOK_P_NE:                                 return 9;
    case TOK_P_AMP:                                               return 8;
    case TOK_P_CARET:                                             return 7;
    case TOK_P_PIPE:                                              return 6;
    case TOK_P_ANDAND:                                            return 5;
    default:                                                      return 4;   /* || */
    }
}

static int expr_prec(const Expr* e)
{
    switch (e->kind)
    {
    case EX_CALL: case EX_INDEX: case EX_MEMBER: case EX_POSTFIX: case EX_NEW:
        return 15;
    case EX_UNARY: case EX_CAST:
        return 14;
    case EX_BINARY:
        return c_binary_prec(e->op);
    case EX_COND:
        return 3;
    case EX_ASSIGN:
        return 2;
    default:
        return 16;
    }
}

/* && || & | ^ << >> : operands that are themselves binary get parentheses,
   so the C is clear and compilers do not warn about precedence. */
static int is_grouping_op(TokenKind op)
{
    return op == TOK_P_ANDAND || op == TOK_P_OROR || op == TOK_P_AMP || op == TOK_P_PIPE ||
           op == TOK_P_CARET || op == TOK_P_SHL || op == TOK_P_SHR;
}

static int is_associative_op(TokenKind op)
{
    return op == TOK_P_ANDAND || op == TOK_P_OROR || op == TOK_P_AMP || op == TOK_P_PIPE ||
           op == TOK_P_CARET;
}

static void ex_operand(Gen* G, StrBuf* sb, const Expr* parent, const Expr* child, int is_right)
{
    int p = expr_prec(parent);

    if (is_grouping_op(parent->op) && child->kind == EX_BINARY &&
        !(!is_right && child->op == parent->op && is_associative_op(parent->op)))
    {
        sb_putc(sb, '(');
        ex(G, sb, child, 0);
        sb_putc(sb, ')');
        return;
    }
    ex(G, sb, child, is_right ? p + 1 : p);
}

static void put_int_literal(StrBuf* sb, const Expr* e)
{
    const char* t = e->text;
    int         binary = t[0] == '0' && (t[1] == 'b' || t[1] == 'B');

    if (binary)
    {
        sb_printf(sb, "0x%llX", (unsigned long long)e->const_value);
    }
    else
    {
        sb_puts(sb, t);
    }
    if (e->sem_type != NULL)
    {
        switch (e->sem_type->base)
        {
        case BT_UINT32: sb_puts(sb, "u");   break;
        case BT_INT64:  sb_puts(sb, "LL");  break;
        case BT_UINT64: sb_puts(sb, "ULL"); break;
        default: break;
        }
    }
}

static void put_call(Gen* G, StrBuf* sb, const Expr* e)
{
    const FuncDecl* f = e->func;
    int             i;

    if (f->kind == FK_METHOD)
    {
        const Expr* callee = e->a;

        use_class(G, f->owner->name);
        sb_printf(sb, "%s_%s(", f->owner->name, f->name);
        if (callee->kind == EX_MEMBER)
        {
            const Expr* base = callee->a;
            if (callee->via_pointer)
            {
                ex(G, sb, base, 2);
            }
            else if (base->kind == EX_UNARY && base->op == TOK_P_STAR)
            {
                ex(G, sb, base->a, 2);                  /* (*p).M()  ->  p */
            }
            else if (is_heap_ident(G, base))
            {
                put_heap_name(G, sb, base);             /* heap object: the variable is the pointer */
            }
            else
            {
                sb_putc(sb, '&');
                ex(G, sb, base, 14);
            }
        }
        else
        {
            G->used_self = 1;
            sb_puts(sb, "self");
        }
        for (i = 0; i < e->nargs; i++)
        {
            sb_puts(sb, ", ");
            ex_arg(G, sb, f, i, e->args[i]);
        }
        sb_putc(sb, ')');
        return;
    }

    if (f->kind == FK_EXTERN)
    {
        if (f->header != NULL)
        {
            set_add(&G->out->sys, f->header);
        }
    }
    else
    {
        use_decl_unit(G, f);
    }
    sb_printf(sb, "%s(", f->name);
    for (i = 0; i < e->nargs; i++)
    {
        if (i > 0)
        {
            sb_puts(sb, ", ");
        }
        ex_arg(G, sb, f, i, e->args[i]);
    }
    sb_putc(sb, ')');
}

static void ex(Gen* G, StrBuf* sb, const Expr* e, int min_prec)
{
    int paren = expr_prec(e) < min_prec;
    int i;

    if (paren)
    {
        sb_putc(sb, '(');
    }

    switch (e->kind)
    {
    case EX_INT:    put_int_literal(sb, e);                                  break;
    case EX_FLOAT:  sb_printf(sb, G->cfg->float_double ? "%s" : "%sf", e->text); break;
    case EX_CHAR:
    case EX_STRING:
    case EX_BOOL:   sb_puts(sb, e->text);                                    break;
    case EX_NULL:   sb_puts(sb, "NULL");                                     break;
    case EX_THIS:
        G->used_self = 1;
        sb_puts(sb, "self");
        break;

    case EX_IDENT:
        if (e->sym == SYM_FIELD && e->implicit_this)
        {
            G->used_self = 1;
            sb_printf(sb, "self->%s", e->text);
        }
        else
        {
            if (e->sym == SYM_GLOBAL)
            {
                use_decl_unit(G, e->var);
            }
            else if (e->sym == SYM_PARAM)
            {
                G->uparams = (const Param**)grow(G->uparams, &G->capuparams, G->nuparams, sizeof(Param*));
                G->uparams[G->nuparams++] = e->param;
            }
            if (is_heap_ident(G, e))
            {
                sb_printf(sb, "(*%s)", e->text);        /* rarely needed: most uses are handled below */
            }
            else
            {
                sb_puts(sb, e->text);
            }
        }
        break;

    case EX_UNARY:
    {
        const char* op = token_text(e->op);
        if (e->op == TOK_P_AMP && is_heap_ident(G, e->a))
        {
            put_heap_name(G, sb, e->a);                 /* &obj of a heap object is the pointer */
            break;
        }
        sb_puts(sb, op);
        if (e->a->kind == EX_UNARY && token_text(e->a->op)[0] == op[0])
        {
            sb_putc(sb, '(');                         /* never produce "--x" from "-(-x)" */
            ex(G, sb, e->a, 0);
            sb_putc(sb, ')');
        }
        else
        {
            ex(G, sb, e->a, 14);
        }
        break;
    }

    case EX_POSTFIX:
        ex(G, sb, e->a, 15);
        sb_puts(sb, token_text(e->op));
        break;

    case EX_BINARY:
        if (e->op == TOK_P_MINUS && e->a->sem_type != NULL && e->b->sem_type != NULL &&
            e->a->sem_type->pointers > 0 && e->b->sem_type->pointers > 0)
        {
            /* pointer difference: C gives ptrdiff_t (64 bits on a PC), Mica says int */
            sb_puts(sb, "(int32_t)(");
            ex_operand(G, sb, e, e->a, 0);
            sb_puts(sb, " - ");
            ex_operand(G, sb, e, e->b, 1);
            sb_putc(sb, ')');
            break;
        }
        ex_operand(G, sb, e, e->a, 0);
        sb_printf(sb, " %s ", token_text(e->op));
        ex_operand(G, sb, e, e->b, 1);
        break;

    case EX_ASSIGN:
    {
        int narrow_compound = e->op != TOK_P_ASSIGN && cg_is_narrow_int(e->a->sem_type) &&
                              is_pure_expr(e->a) && cg_is_int(e->b->sem_type);
        if (narrow_compound)
        {
            /* x += y  ->  x = (uint8_t)(x + y) */
            const char* full = token_text(e->op);
            size_t      n = strlen(full) - 1;            /* drop the '=' */
            ex(G, sb, e->a, 14);
            sb_puts(sb, " = (");
            put_ctype(G, sb, e->a->sem_type);
            sb_puts(sb, ")(");
            ex(G, sb, e->a, 13);
            sb_putc(sb, ' ');
            sb_putn(sb, full, n);
            sb_putc(sb, ' ');
            ex(G, sb, e->b, 16);
            sb_putc(sb, ')');
        }
        else
        {
            ex(G, sb, e->a, 14);
            sb_printf(sb, " %s ", token_text(e->op));
            ex_to(G, sb, e->a->sem_type, e->b, 2);
        }
        break;
    }

    case EX_COND:
        ex(G, sb, e->a, 4);
        sb_puts(sb, " ? ");
        ex(G, sb, e->b, 2);
        sb_puts(sb, " : ");
        ex(G, sb, e->c, 3);
        break;

    case EX_CALL:
        put_call(G, sb, e);
        break;

    case EX_INDEX:
        ex(G, sb, e->a, 15);
        sb_putc(sb, '[');
        ex(G, sb, e->b, 0);
        sb_putc(sb, ']');
        break;

    case EX_MEMBER:
        if (!e->via_pointer && e->a->kind == EX_UNARY && e->a->op == TOK_P_STAR)
        {
            ex(G, sb, e->a->a, 15);                   /* (*p).x  ->  p->x */
            sb_puts(sb, "->");
        }
        else if (!e->via_pointer && is_heap_ident(G, e->a))
        {
            put_heap_name(G, sb, e->a);               /* heap object: obj.x  ->  obj->x */
            sb_puts(sb, "->");
        }
        else
        {
            ex(G, sb, e->a, 15);
            sb_puts(sb, e->via_pointer ? "->" : ".");
        }
        sb_puts(sb, e->text);
        break;

    case EX_CAST:
        sb_putc(sb, '(');
        put_ctype(G, sb, e->type);
        sb_putc(sb, ')');
        if (e->type->pointers > 0 && cg_is_int(e->a->sem_type))
        {
            sb_puts(sb, "(uintptr_t)");              /* a constant address: no size-mismatch warnings */
        }
        ex(G, sb, e->a, 14);
        break;

    case EX_SIZEOF:
        if (e->type == NULL && e->a->kind == EX_IDENT && e->a->var != NULL && e->a->var->is_array &&
            ((e->a->sym == SYM_LOCAL && is_heap_array(G, e->a->var, 0)) ||
             (e->a->sym == SYM_GLOBAL && (e->a->var->at_address != NULL || is_heap_array(G, e->a->var, 1)))))
        {
            /* the C variable of a heap array is a pointer, but sizeof(array) must stay the whole array */
            sb_puts(sb, "(sizeof(");
            put_ctype(G, sb, e->a->var->type);
            sb_printf(sb, ") * %lld)", e->a->var->array_len);
            if (e->a->sym == SYM_GLOBAL)
            {
                use_decl_unit(G, e->a->var);
            }
            break;
        }
        sb_puts(sb, "sizeof(");
        if (e->type != NULL)
        {
            put_ctype(G, sb, e->type);
        }
        else
        {
            ex(G, sb, e->a, 0);
        }
        sb_putc(sb, ')');
        break;

    case EX_NEW:
        use_class(G, e->text);
        if (e->owner != NULL)
        {
            put_ctor_name(sb, e->owner, e->func, "New");
        }
        sb_putc(sb, '(');
        for (i = 0; i < e->nargs; i++)
        {
            if (i > 0)
            {
                sb_puts(sb, ", ");
            }
            ex_arg(G, sb, e->func, i, e->args[i]);
        }
        sb_putc(sb, ')');
        break;
    }

    if (paren)
    {
        sb_putc(sb, ')');
    }
}

/* ======================================================================
   Statements
   ====================================================================== */

static void emit_stmt(Gen* G, const Stmt* st);

static int is_literal_expr(const Expr* e)
{
    switch (e->kind)
    {
    case EX_INT: case EX_FLOAT: case EX_CHAR: case EX_STRING: case EX_BOOL: case EX_NULL:
        return 1;
    case EX_UNARY:
        return e->op == TOK_P_MINUS && e->a->kind == EX_INT;
    default:
        return 0;
    }
}

static void emit_braced(Gen* G, const Stmt* body, int barrier)
{
    int i;
    int dead = sema_terminates(body);

    line(G, "{");
    G->indent++;
    if (barrier != 0)
    {
        scope_push(G, barrier);
    }
    scope_push(G, 0);
    if (body->kind == ST_BLOCK)
    {
        for (i = 0; i < body->nstmts; i++)
        {
            emit_stmt(G, body->stmts[i]);
        }
    }
    else
    {
        emit_stmt(G, body);
    }
    scope_pop(G, !dead);
    if (barrier != 0)
    {
        scope_pop(G, 0);
    }
    G->indent--;
    line(G, "}");
}

static void emit_var(Gen* G, const VarDecl* v)
{
    StrBuf s = { NULL, 0, 0 };
    int    i;

    if (v->is_object && is_big_stack(G, v->cls) && G->cur_func != NULL && G->cur_func->isr_reachable)
    {
        gen_error(G, G->units[G->cur_unit]->filename, v->line, v->column,
                  "'%s' is too big for the stack (over %ld bytes), so it would be allocated from the heap, which "
                  "is not allowed in code that runs in interrupt handler '%s'; make it smaller, make it global, "
                  "or raise stack_object_limit", v->name, G->cfg->stack_limit, G->cur_func->isr_root->name);
    }
    if (v->is_array && is_heap_array(G, v, 0) && G->cur_func != NULL && G->cur_func->isr_reachable)
    {
        gen_error(G, G->units[G->cur_unit]->filename, v->line, v->column,
                  "array '%s' is too big for the stack (over %ld bytes), so it would be allocated from the heap, "
                  "which is not allowed in code that runs in interrupt handler '%s'; make it smaller, make it "
                  "global, or raise stack_object_limit", v->name, G->cfg->stack_limit,
                  G->cur_func->isr_root->name);
    }

    if (v->is_object)
    {
        int big = is_big_stack(G, v->cls);        /* too big for the stack: allocate it */

        use_class(G, v->type->class_name);
        if (big)
        {
            line(G, "%s* %s = (%s*)M_ALLOC_CHECKED(sizeof(%s));", v->type->class_name, v->name,
                 v->type->class_name, v->type->class_name);
        }
        else
        {
            line(G, "%s %s;", v->type->class_name, v->name);
        }
        put_ctor_name(&s, v->cls, v->ctor, "Construct");
        sb_printf(&s, "(%s%s", big ? "" : "&", v->name);
        for (i = 0; i < v->nctor_args; i++)
        {
            sb_puts(&s, ", ");
            ex_arg(G, &s, v->ctor, i, v->ctor_args[i]);
        }
        sb_putc(&s, ')');
        line(G, "%s;", sb_str(&s));
        if (big || needs_destruct(G, v->cls))
        {
            StrBuf stmt = { NULL, 0, 0 };
            if (big)
            {
                sb_printf(&stmt, "%s_Delete(%s);", v->cls->name, v->name);
            }
            else
            {
                sb_printf(&stmt, "%s_Destruct(&%s);", v->cls->name, v->name);
            }
            add_cleanup(G, sb_str(&stmt));
            sb_free(&stmt);
        }
        sb_free(&s);
        return;
    }

    if (v->is_array && is_heap_array(G, v, 0))
    {
        /* big local array: allocated, filled, and freed when the scope ends */
        StrBuf et   = { NULL, 0, 0 };
        StrBuf stmt = { NULL, 0, 0 };

        note_heap_array(G, G->units[G->cur_unit]->filename, v);
        put_ctype(G, &et, v->type);
        line(G, "%s* %s = (%s*)M_ALLOC_CHECKED(sizeof(%s) * %lld);", sb_str(&et), v->name, sb_str(&et),
             sb_str(&et), v->array_len);
        if (v->has_init_list)
        {
            if (v->ninit < v->array_len)
            {
                line(G, "memset(%s, 0, sizeof(%s) * %lld);", v->name, sb_str(&et), v->array_len);
            }
            for (i = 0; i < v->ninit; i++)
            {
                StrBuf el = { NULL, 0, 0 };
                ex_to(G, &el, v->type, v->init_list[i], 2);
                line(G, "%s[%d] = %s;", v->name, i, sb_str(&el));
                sb_free(&el);
            }
        }
        sb_printf(&stmt, "M_FREE(%s);", v->name);
        add_cleanup(G, sb_str(&stmt));
        sb_free(&stmt);
        sb_free(&et);
        sb_free(&s);
        return;
    }

    put_decl(G, &s, v->type, v->name, v->is_array, v->array_len);
    if (v->init != NULL)
    {
        sb_puts(&s, " = ");
        ex_to(G, &s, v->type, v->init, 2);
    }
    else if (v->has_init_list)
    {
        sb_puts(&s, " = { ");
        for (i = 0; i < v->ninit; i++)
        {
            if (i > 0)
            {
                sb_puts(&s, ", ");
            }
            ex_to(G, &s, v->type, v->init_list[i], 2);
        }
        sb_puts(&s, " }");
    }
    line(G, "%s;", sb_str(&s));
    sb_free(&s);
}

static void emit_if(Gen* G, const Stmt* st, int is_else_if)
{
    StrBuf cond = { NULL, 0, 0 };

    ex(G, &cond, st->expr, 0);
    line(G, "%sif (%s)", is_else_if ? "else " : "", sb_str(&cond));
    sb_free(&cond);
    emit_braced(G, st->body, 0);
    if (st->else_body != NULL)
    {
        if (st->else_body->kind == ST_IF)
        {
            emit_if(G, st->else_body, 1);
        }
        else
        {
            line(G, "else");
            emit_braced(G, st->else_body, 0);
        }
    }
}

static int section_declares(const SwitchSection* sec)
{
    int i;
    for (i = 0; i < sec->nstmts; i++)
    {
        if (sec->stmts[i]->kind == ST_VAR)
        {
            return 1;
        }
    }
    return 0;
}

static void emit_switch(Gen* G, const Stmt* st)
{
    StrBuf v = { NULL, 0, 0 };
    int    i, j;

    ex(G, &v, st->expr, 0);
    line(G, "switch (%s)", sb_str(&v));
    sb_free(&v);
    line(G, "{");
    G->indent++;
    scope_push(G, 2);                                   /* 'break' target */

    for (i = 0; i < st->nsections; i++)
    {
        const SwitchSection* sec = st->sections[i];
        int                  braced = section_declares(sec);
        int                  dead = 0;

        for (j = 0; j < sec->nlabels; j++)
        {
            StrBuf lab = { NULL, 0, 0 };
            ex(G, &lab, sec->labels[j], 0);
            line(G, "case %s:", sb_str(&lab));
            sb_free(&lab);
        }
        if (sec->has_default)
        {
            line(G, "default:");
        }

        G->indent++;
        if (braced)
        {
            line(G, "{");
            G->indent++;
        }
        scope_push(G, 0);
        for (j = 0; j < sec->nstmts; j++)
        {
            emit_stmt(G, sec->stmts[j]);
            if (sema_terminates(sec->stmts[j]))
            {
                dead = 1;
            }
        }
        scope_pop(G, !dead);
        if (braced)
        {
            G->indent--;
            line(G, "}");
        }
        G->indent--;
    }

    scope_pop(G, 0);
    G->indent--;
    line(G, "}");
}

static void emit_for(Gen* G, const Stmt* st)
{
    StrBuf head = { NULL, 0, 0 };

    sb_puts(&head, "for (");
    if (st->init != NULL)
    {
        if (st->init->kind == ST_VAR)
        {
            const VarDecl* v = st->init->var;
            if (v->is_object || v->is_array)
            {
                gen_error(G, G->units[G->cur_unit]->filename, v->line, v->column,
                          "objects and arrays cannot be declared in a 'for' initialiser yet; "
                          "declare '%s' before the loop", v->name);
            }
            else
            {
                put_decl(G, &head, v->type, v->name, 0, 0);
                if (v->init != NULL)
                {
                    sb_puts(&head, " = ");
                    ex_to(G, &head, v->type, v->init, 2);
                }
            }
        }
        else
        {
            ex(G, &head, st->init->expr, 0);
        }
    }
    sb_puts(&head, "; ");
    if (st->expr != NULL)
    {
        ex(G, &head, st->expr, 0);
    }
    sb_puts(&head, "; ");
    if (st->step != NULL)
    {
        ex(G, &head, st->step, 0);
    }
    sb_putc(&head, ')');
    line(G, "%s", sb_str(&head));
    sb_free(&head);
    emit_braced(G, st->body, 1);
}

static void emit_stmt(Gen* G, const Stmt* st)
{
    StrBuf s = { NULL, 0, 0 };

    if (st->kind != ST_BLOCK && st->kind != ST_EMPTY)
    {
        put_line_directive(G, st->line);
    }

    switch (st->kind)
    {
    case ST_BLOCK:
        emit_braced(G, st, 0);
        break;

    case ST_VAR:
        emit_var(G, st->var);
        break;

    case ST_IF:
        emit_if(G, st, 0);
        break;

    case ST_WHILE:
        ex(G, &s, st->expr, 0);
        line(G, "while (%s)", sb_str(&s));
        emit_braced(G, st->body, 1);
        break;

    case ST_DO:
        line(G, "do");
        emit_braced(G, st->body, 1);
        ex(G, &s, st->expr, 0);
        line(G, "while (%s);", sb_str(&s));
        break;

    case ST_FOR:
        emit_for(G, st);
        break;

    case ST_SWITCH:
        emit_switch(G, st);
        break;

    case ST_RETURN:
        if (st->expr != NULL)
        {
            ex_to(G, &s, G->cur_func->ret, st->expr, 0);
            if (G->ncleanups == 0)
            {
                line(G, "return %s;", sb_str(&s));
            }
            else if (is_literal_expr(st->expr))
            {
                unwind_to(G, 0);                       /* a constant cannot be changed by the destructors */
                line(G, "return %s;", sb_str(&s));
            }
            else
            {
                StrBuf decl = { NULL, 0, 0 };
                put_decl(G, &decl, G->cur_func->ret, "mica_ret", 0, 0);
                line(G, "{");
                G->indent++;
                line(G, "%s = %s;", sb_str(&decl), sb_str(&s));
                unwind_to(G, 0);
                line(G, "return mica_ret;");
                G->indent--;
                line(G, "}");
                sb_free(&decl);
            }
        }
        else
        {
            unwind_to(G, 0);
            line(G, "return;");
        }
        break;

    case ST_BREAK:
    case ST_CONTINUE:
    {
        int b = find_barrier(G, st->kind == ST_CONTINUE);

        if (b >= 0)
        {
            unwind_to(G, b + 1);
        }
        line(G, st->kind == ST_BREAK ? "break;" : "continue;");
        break;
    }

    case ST_DELETE:
        use_class(G, st->expr->sem_type->class_name);
        ex(G, &s, st->expr, 2);
        line(G, "%s_Delete(%s);", st->expr->sem_type->class_name, sb_str(&s));
        break;

    case ST_EXPR:
        ex(G, &s, st->expr, 0);
        line(G, "%s;", sb_str(&s));
        break;

    case ST_EMPTY:
        break;

    case ST_CRITICAL:
    {
        /* interrupts off for the block; the previous state is restored at the end and before any
           return / break / continue that leaves it (the same cleanup machinery as destructors) */
        char    name[24];
        StrBuf  exit_stmt = { NULL, 0, 0 };
        int     dead = sema_terminates(st->body);
        int     k;

        G->critical_depth++;
        snprintf(name, sizeof name, "mica_cs%d", G->critical_depth);
        G->out->uses_critical = 1;
        line(G, "{");
        G->indent++;
        scope_push(G, 0);
        line(G, "M_CRITICAL_ENTER(%s);", name);
        sb_printf(&exit_stmt, "M_CRITICAL_EXIT(%s);", name);
        add_cleanup(G, sb_str(&exit_stmt));
        sb_free(&exit_stmt);
        for (k = 0; k < st->body->nstmts; k++)
        {
            emit_stmt(G, st->body->stmts[k]);
        }
        scope_pop(G, !dead);
        G->indent--;
        line(G, "}");
        G->critical_depth--;
        break;
    }
    }
    sb_free(&s);
}

/* ======================================================================
   Functions and classes
   ====================================================================== */

static void put_func_name(StrBuf* sb, const FuncDecl* f)
{
    switch (f->kind)
    {
    case FK_METHOD: sb_printf(sb, "%s_%s", f->owner->name, f->name);      break;
    case FK_CTOR:   put_ctor_name(sb, f->owner, f, "Construct");          break;
    case FK_DTOR:   sb_printf(sb, "%s_Destruct", f->owner->name);         break;
    default:        sb_puts(sb, f->name);                                 break;
    }
}

static void put_params(Gen* G, StrBuf* sb, const FuncDecl* f, int has_self)
{
    int i;
    int first = 1;

    sb_putc(sb, '(');
    if (has_self)
    {
        sb_printf(sb, "%s* self", f->owner->name);
        first = 0;
    }
    for (i = 0; i < f->nparams; i++)
    {
        if (!first)
        {
            sb_puts(sb, ", ");
        }
        first = 0;
        put_decl(G, sb, f->params[i]->type, f->params[i]->name, f->params[i]->is_array, 0);
    }
    if (first)
    {
        sb_puts(sb, "void");
    }
    sb_putc(sb, ')');
}

/* e.g. "static int32_t Vec_Dot(Vec* self, Vec* o)" (no ';' and no body) */
static void put_signature(Gen* G, StrBuf* sb, const FuncDecl* f)
{
    int has_self = f->kind == FK_METHOD || f->kind == FK_CTOR || f->kind == FK_DTOR;

    if (f->is_interrupt)
    {
        /* mlib.h maps this to the compiler's interrupt attribute (default: nothing) */
        sb_printf(sb, "M_INTERRUPT(%s) ", f->name);
    }
    if (is_static_func(f))
    {
        sb_puts(sb, "static ");
    }
    G->in_main_sig = is_main_func(f);
    if (f->kind == FK_CTOR || f->kind == FK_DTOR)
    {
        sb_puts(sb, "void");
    }
    else
    {
        put_ctype(G, sb, f->ret);
    }
    sb_putc(sb, ' ');
    put_func_name(sb, f);
    put_params(G, sb, f, has_self);
    G->in_main_sig = 0;
}

static void emit_function(Gen* G, FuncDecl* f)
{
    StrBuf sig = { NULL, 0, 0 };
    int    i;
    int    dead;

    size_t body_pos;
    StrBuf voids = { NULL, 0, 0 };

    G->cur_func = f;
    G->cur_cls  = f->owner;
    G->nscopes  = 0;
    G->ncleanups = 0;
    G->used_self = 0;
    G->nuparams  = 0;

    put_line_directive(G, f->line);
    put_signature(G, &sig, f);
    line(G, "%s", sb_str(&sig));
    sb_free(&sig);
    line(G, "{");
    body_pos = G->out->sb.len;
    G->indent++;
    scope_push(G, 0);

    if (f->owner != NULL && (f->kind == FK_CTOR || f->kind == FK_DTOR))
    {
        for (i = 0; i < f->owner->nmembers; i++)
        {
            const Member* m = f->owner->members[i];
            if (m->kind != MEM_FIELD || !m->field->is_object || m->field->cls == NULL)
            {
                continue;
            }
            if (f->kind == FK_CTOR)
            {
                StrBuf c = { NULL, 0, 0 };
                use_class(G, m->field->cls->name);
                put_ctor_name(&c, m->field->cls, m->field->ctor, "Construct");
                line(G, "%s(&self->%s);", sb_str(&c), m->field->name);
                sb_free(&c);
                G->used_self = 1;
            }
            else if (needs_destruct(G, m->field->cls))
            {
                StrBuf a = { NULL, 0, 0 };
                G->used_self = 1;
                use_class(G, m->field->cls->name);
                sb_printf(&a, "%s_Destruct(&self->%s);", m->field->cls->name, m->field->name);
                add_cleanup(G, sb_str(&a));
                sb_free(&a);
            }
        }
    }

    /* main: set up the global objects first, tear them down on every way out */
    if (is_main_func(f))
    {
        int u;
        for (u = 0; u < G->nunits; u++)
        {
            if (G->ugen[u].init_globals)
            {
                if (u != G->cur_unit)
                {
                    set_add(&G->out->units, G->ugen[u].cname);
                }
                line(G, "%s_InitGlobals();", G->ugen[u].cname);
            }
        }
        for (u = 0; u < G->nunits; u++)
        {
            if (G->ugen[u].done_globals)
            {
                StrBuf d = { NULL, 0, 0 };
                sb_printf(&d, "%s_DoneGlobals();", G->ugen[u].cname);
                add_cleanup(G, sb_str(&d));
                sb_free(&d);
            }
        }
    }

    for (i = 0; i < f->body->nstmts; i++)
    {
        emit_stmt(G, f->body->stmts[i]);
    }
    dead = sema_terminates(f->body);
    scope_pop(G, !dead);
    if (is_main_func(f) && !dead)
    {
        line(G, "return 0;");
    }
    G->indent--;
    line(G, "}");

    /* parameters the body never mentions would make C compilers warn */
    if (f->owner != NULL && f->kind != FK_FUNCTION && !G->used_self)
    {
        sb_puts(&voids, "    (void)self;\n");
    }
    for (i = 0; i < f->nparams; i++)
    {
        int used = 0;
        int j;
        for (j = 0; j < G->nuparams; j++)
        {
            if (G->uparams[j] == f->params[i])
            {
                used = 1;
            }
        }
        if (!used && f->params[i]->name != NULL)
        {
            sb_printf(&voids, "    (void)%s;\n", f->params[i]->name);
        }
    }
    if (voids.len > 0)
    {
        sb_insert(&G->out->sb, body_pos, sb_str(&voids));
    }
    sb_free(&voids);
    G->cur_func = NULL;
    G->cur_cls  = NULL;
}

/* The constructor that Mica makes up when a class declares none. */
static void emit_implicit_construct(Gen* G, ClassDecl* cd)
{
    int i;
    int uses_self = 0;
    G->nscopes = 0;
    G->ncleanups = 0;
    put_line_directive(G, cd->line);
    line(G, "void %s_Construct(%s* self)", cd->name, cd->name);
    line(G, "{");
    G->indent++;
    for (i = 0; i < cd->nmembers; i++)
    {
        const Member* m = cd->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && m->field->cls != NULL)
        {
            StrBuf c = { NULL, 0, 0 };
            use_class(G, m->field->cls->name);
            put_ctor_name(&c, m->field->cls, m->field->ctor, "Construct");
            line(G, "%s(&self->%s);", sb_str(&c), m->field->name);
            sb_free(&c);
            uses_self = 1;
        }
    }
    if (!uses_self)
    {
        line(G, "(void)self;");
    }
    G->indent--;
    line(G, "}");
}

/* A destructor for classes that only need to destroy their embedded objects. */
static void emit_implicit_destruct(Gen* G, ClassDecl* cd)
{
    int i;
    put_line_directive(G, cd->line);
    line(G, "void %s_Destruct(%s* self)", cd->name, cd->name);
    line(G, "{");
    G->indent++;
    for (i = cd->nmembers - 1; i >= 0; i--)
    {
        const Member* m = cd->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && m->field->cls != NULL &&
            needs_destruct(G, m->field->cls))
        {
            use_class(G, m->field->cls->name);
            line(G, "%s_Destruct(&self->%s);", m->field->cls->name, m->field->name);
        }
    }
    line(G, "(void)self;");
    G->indent--;
    line(G, "}");
}

static void put_banner(StrBuf* sb, const char* source)
{
    const char* leaf = source;
    const char* p;
    for (p = source; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            leaf = p + 1;
        }
    }
    sb_printf(sb, "/* Generated by Mica from %s - do not edit; changes are lost on the next build. */\n", leaf);
}

static char* make_guard(const char* name)
{
    size_t n = strlen(name);
    char*  g = (char*)xrealloc(NULL, n + 3);
    size_t i;
    for (i = 0; i < n; i++)
    {
        char c = name[i];
        g[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    g[n] = '_';
    g[n + 1] = 'H';
    g[n + 2] = '\0';
    return g;
}

static void add_file(Gen* G, const char* name, const StrBuf* content)
{
    G->files = (OutFile*)grow(G->files, &G->capfiles, G->nfiles, sizeof(OutFile));
    G->files[G->nfiles].name    = xstrdup(name);
    G->files[G->nfiles].content = xstrdup(sb_str(content));
    G->nfiles++;
}

/* #include lines: own header, system headers, then project headers */
static void put_includes(StrBuf* sb, const Out* o, const char* own_header, const char* skip_class)
{
    int i;
    if (own_header != NULL)
    {
        sb_printf(sb, "#include \"%s\"\n", own_header);
    }
    for (i = 0; i < o->sys.count; i++)
    {
        sb_printf(sb, "#include <%s>\n", o->sys.items[i]);
    }
    for (i = 0; i < o->classes.count; i++)
    {
        if (skip_class == NULL || strcmp(o->classes.items[i], skip_class) != 0)
        {
            sb_printf(sb, "#include \"%s.h\"\n", o->classes.items[i]);
        }
    }
    for (i = 0; i < o->units.count; i++)
    {
        sb_printf(sb, "#include \"%s.h\"\n", o->units.items[i]);
    }
}

/* A program that uses 'critical' must say how to switch interrupts off for its target. Without
   the two macros the build stops here, instead of silently producing a data race. */
static void put_critical_check(StrBuf* sb, const Out* o)
{
    if (o->uses_critical)
    {
        sb_puts(sb, "\n#ifndef M_CRITICAL_ENTER\n"
                    "#error \"This program uses 'critical' blocks: define M_CRITICAL_ENTER(state) and "
                    "M_CRITICAL_EXIT(state) for your target in mlib.h (see the examples there) or with -D\"\n"
                    "#endif\n");
    }
}

static void gen_class(Gen* G, ClassGen* cg)
{
    ClassDecl*  cd = cg->decl;
    Out         h, c;
    StrBuf      file = { NULL, 0, 0 };
    StrBuf      fname = { NULL, 0, 0 };
    StrBuf      s = { NULL, 0, 0 };
    char*       guard = make_guard(cd->name);
    int         i, j;
    int         has_fields = 0;
    int         destruct_needed = needs_destruct(G, cd);
    const char* source = cg->unit->filename;

    memset(&h, 0, sizeof h);
    memset(&c, 0, sizeof c);
    G->own_class = cd->name;
    G->src_path  = absolute_path(source);
    G->cur_unit  = -1;
    {
        int u;
        for (u = 0; u < G->nunits; u++)
        {
            if (G->units[u] == cg->unit) { G->cur_unit = u; }
        }
    }

    /* ---- header ---- */
    G->out = &h;
    G->indent = 0;
    {
        StrBuf body = { NULL, 0, 0 };
        StrSet by_value = { NULL, 0, 0 };

        sb_printf(&body, "struct %s_T\n{\n", cd->name);
        for (i = 0; i < cd->nmembers; i++)
        {
            const Member* m = cd->members[i];
            if (m->kind != MEM_FIELD)
            {
                continue;
            }
            has_fields = 1;
            sb_puts(&body, "    ");
            put_decl(G, &body, m->field->type, m->field->name, m->field->is_array, m->field->array_len);
            sb_puts(&body, ";\n");
            if (m->field->is_object && m->field->cls != NULL)
            {
                set_add(&by_value, m->field->cls->name);
            }
        }
        if (!has_fields)
        {
            sb_puts(&body, "    uint8_t mica_unused;      /* C does not allow an empty struct */\n");
        }
        sb_puts(&body, "};\n\n");

        /* prototypes: everything that is not private */
        if (cd->nctors == 0)
        {
            sb_printf(&body, "void %s_Construct(%s* self);\n", cd->name, cd->name);
        }
        for (i = 0; i < cd->nmembers; i++)
        {
            const Member* m = cd->members[i];
            if (m->kind == MEM_FUNC && !is_static_func(m->func))
            {
                put_signature(G, &body, m->func);
                sb_puts(&body, ";\n");
            }
        }
        if (destruct_needed && cd->dtor == NULL)
        {
            sb_printf(&body, "void %s_Destruct(%s* self);\n", cd->name, cd->name);
        }
        for (i = 0; i < G->nnews; i++)
        {
            if (G->news[i].cls == cd && (G->news[i].ctor == NULL || !is_static_func(G->news[i].ctor)))
            {
                const FuncDecl* ct = G->news[i].ctor;
                sb_printf(&body, "%s* ", cd->name);
                put_ctor_name(&body, cd, ct, "New");
                sb_putc(&body, '(');
                if (ct == NULL || ct->nparams == 0)
                {
                    sb_puts(&body, "void");
                }
                for (j = 0; ct != NULL && j < ct->nparams; j++)
                {
                    if (j > 0)
                    {
                        sb_puts(&body, ", ");
                    }
                    put_decl(G, &body, ct->params[j]->type, ct->params[j]->name, ct->params[j]->is_array, 0);
                }
                sb_puts(&body, ");\n");
            }
        }
        for (i = 0; i < G->ndels; i++)
        {
            if (G->dels[i] == cd && !(cd->dtor != NULL && is_static_func(cd->dtor)))
            {
                sb_printf(&body, "void %s_Delete(%s* obj);\n", cd->name, cd->name);
            }
        }

        put_banner(&file, source);
        sb_printf(&file, "#ifndef %s\n#define %s\n\n#include \"mlib.h\"\n#include \"mica_types.h\"\n", guard, guard);
        for (i = 0; i < by_value.count; i++)
        {
            sb_printf(&file, "#include \"%s.h\"\n", by_value.items[i]);
        }
        sb_putc(&file, '\n');
        sb_puts(&file, sb_str(&body));
        sb_printf(&file, "\n#endif /* %s */\n", guard);
        sb_printf(&fname, "%s.h", cd->name);
        add_file(G, sb_str(&fname), &file);
        sb_free(&body);
        set_free(&by_value);
        sb_free(&file);
        sb_free(&fname);
    }

    /* ---- source ---- */
    G->out = &c;
    G->indent = 0;
    G->nscopes = 0;
    G->ncleanups = 0;
    {
        int first_static = 1;

        /* A class judged small was estimated against the limits; make the C compiler
           confirm it, so a wrong estimate stops the build instead of overflowing the stack. */
        if ((G->cfg->stack_limit > 0 && cg->used_local && !is_big_stack(G, cd)) ||
            (G->cfg->global_limit > 0 && cg->used_global && !is_big_global(G, cd)))
        {
            line(G, "/* Mica estimated %s at about %ld bytes. If a line below fails to compile, the estimate",
                 cd->name, cg->size);
            line(G, "   is too low for this C compiler: check pointer_size in mica.cfg. */");
        }
        if (G->cfg->stack_limit > 0 && cg->used_local && !is_big_stack(G, cd))
        {
            line(G, "M_STATIC_ASSERT(sizeof(%s) <= %ldu, mica_%s_fits_stack_limit);", cd->name,
                 G->cfg->stack_limit, cd->name);
            first_static = 0;
        }
        if (G->cfg->global_limit > 0 && cg->used_global && !is_big_global(G, cd))
        {
            line(G, "M_STATIC_ASSERT(sizeof(%s) <= %ldu, mica_%s_fits_global_limit);", cd->name,
                 G->cfg->global_limit, cd->name);
            first_static = 0;
        }
        if (!first_static)
        {
            sb_putc(&c.sb, '\n');
            first_static = 1;
        }

        /* static prototypes so functions can call each other in any order */
        for (i = 0; i < cd->nmembers; i++)
        {
            const Member* m = cd->members[i];
            if (m->kind == MEM_FUNC && is_static_func(m->func))
            {
                put_signature(G, &c.sb, m->func);
                sb_puts(&c.sb, ";\n");
                first_static = 0;
            }
        }
        if (!first_static)
        {
            sb_putc(&c.sb, '\n');
        }

        if (cd->nctors == 0)
        {
            emit_implicit_construct(G, cd);
            sb_putc(&c.sb, '\n');
        }
        for (i = 0; i < cd->nmembers; i++)
        {
            const Member* m = cd->members[i];
            if (m->kind == MEM_FUNC)
            {
                emit_function(G, m->func);
                sb_putc(&c.sb, '\n');
            }
        }
        if (destruct_needed && cd->dtor == NULL)
        {
            emit_implicit_destruct(G, cd);
            sb_putc(&c.sb, '\n');
        }

        /* Foo_New: allocate + construct */
        for (i = 0; i < G->nnews; i++)
        {
            const FuncDecl* ct = G->news[i].ctor;
            StrBuf          name = { NULL, 0, 0 };
            StrBuf          ctor = { NULL, 0, 0 };

            if (G->news[i].cls != cd)
            {
                continue;
            }
            put_ctor_name(&name, cd, ct, "New");
            put_ctor_name(&ctor, cd, ct, "Construct");
            s.len = 0;
            if (ct != NULL && is_static_func(ct))
            {
                sb_puts(&s, "static ");
            }
            sb_printf(&s, "%s* %s(", cd->name, sb_str(&name));
            if (ct == NULL || ct->nparams == 0)
            {
                sb_puts(&s, "void");
            }
            for (j = 0; ct != NULL && j < ct->nparams; j++)
            {
                if (j > 0)
                {
                    sb_puts(&s, ", ");
                }
                put_decl(G, &s, ct->params[j]->type, ct->params[j]->name, ct->params[j]->is_array, 0);
            }
            sb_putc(&s, ')');
            put_line_directive(G, cd->line);
            line(G, "%s", sb_str(&s));
            line(G, "{");
            G->indent++;
            line(G, "%s* obj = (%s*)M_ALLOC(sizeof(%s));", cd->name, cd->name, cd->name);
            line(G, "if (obj != NULL)");
            line(G, "{");
            G->indent++;
            s.len = 0;
            sb_printf(&s, "%s(obj", sb_str(&ctor));
            for (j = 0; ct != NULL && j < ct->nparams; j++)
            {
                sb_printf(&s, ", %s", ct->params[j]->name);
            }
            sb_putc(&s, ')');
            line(G, "%s;", sb_str(&s));
            G->indent--;
            line(G, "}");
            line(G, "return obj;");
            G->indent--;
            line(G, "}");
            sb_putc(&c.sb, '\n');
            sb_free(&name);
            sb_free(&ctor);
        }

        /* Foo_Delete: destruct + free */
        for (i = 0; i < G->ndels; i++)
        {
            if (G->dels[i] != cd)
            {
                continue;
            }
            put_line_directive(G, cd->line);
            line(G, "%svoid %s_Delete(%s* obj)", (cd->dtor != NULL && is_static_func(cd->dtor)) ? "static " : "",
                 cd->name, cd->name);
            line(G, "{");
            G->indent++;
            line(G, "if (obj != NULL)");
            line(G, "{");
            G->indent++;
            if (destruct_needed)
            {
                line(G, "%s_Destruct(obj);", cd->name);
            }
            line(G, "M_FREE(obj);");
            G->indent--;
            line(G, "}");
            G->indent--;
            line(G, "}");
            sb_putc(&c.sb, '\n');
        }

        {
            StrBuf head = { NULL, 0, 0 };
            StrBuf hname = { NULL, 0, 0 };
            sb_printf(&hname, "%s.h", cd->name);
            put_banner(&head, source);
            put_includes(&head, &c, sb_str(&hname), cd->name);
            put_critical_check(&head, &c);
            sb_putc(&head, '\n');
            sb_puts(&head, sb_str(&c.sb));
            sb_printf(&fname, "%s.c", cd->name);
            add_file(G, sb_str(&fname), &head);
            sb_free(&head);
            sb_free(&hname);
            sb_free(&fname);
        }
    }

    free(guard);
    out_free(&h);
    out_free(&c);
    sb_free(&s);
    free(G->src_path);
    G->src_path  = NULL;
    G->own_class = NULL;
    G->out = NULL;
}

/* ======================================================================
   Source units (functions and globals that are not in a class)
   ====================================================================== */

static void put_global_decl(Gen* G, StrBuf* sb, const VarDecl* v, int as_extern)
{
    if (as_extern)
    {
        sb_puts(sb, "extern ");
    }
    else if (var_is_private(v))
    {
        sb_puts(sb, "static ");
    }
    put_decl(G, sb, v->type, v->name, v->is_array, v->array_len);
}

static void gen_unit(Gen* G, int ui)
{
    UnitGen*    ug = &G->ugen[ui];
    Unit*       unit = ug->unit;
    Out         h, c;
    StrBuf      hbody = { NULL, 0, 0 };
    StrBuf      file  = { NULL, 0, 0 };
    StrBuf      fname = { NULL, 0, 0 };
    StrBuf      s     = { NULL, 0, 0 };
    StrBuf      inits = { NULL, 0, 0 };         /* body of <unit>_InitGlobals */
    StrSet      dones = { NULL, 0, 0 };         /* lines of <unit>_DoneGlobals, in construction order */
    char*       guard;
    int         i, j;
    int         any_static_proto = 0;

    memset(&h, 0, sizeof h);
    memset(&c, 0, sizeof c);
    G->own_class = NULL;
    G->src_path  = absolute_path(unit->filename);
    G->cur_unit  = ui;

    /* globals */
    G->out = &c;
    G->indent = 0;
    for (i = 0; i < unit->nitems; i++)
    {
        const TopItem* it = unit->items[i];
        if (it->kind != TOP_VAR)
        {
            continue;
        }
        if (it->var->at_address != NULL)
        {
            /* A hardware register (or a block of them): no storage, a macro for the access.
               #ifndef lets a test build replace it with a RAM variable: -DGPIOA_ODR=sim_odr */
            const VarDecl* v = it->var;
            StrBuf         body = { NULL, 0, 0 };
            StrBuf         addr = { NULL, 0, 0 };
            StrBuf         def  = { NULL, 0, 0 };

            if (v->is_object)
            {
                sb_printf(&body, "(*(%s*)(uintptr_t)", v->type->class_name);
            }
            else if (v->is_array)
            {
                sb_puts(&body, "((");
                put_ctype(G, &body, v->type);
                sb_puts(&body, "*)(uintptr_t)");
            }
            else
            {
                sb_puts(&body, "(*(");
                put_ctype(G, &body, v->type);
                sb_puts(&body, "*)(uintptr_t)");
            }
            ex(G, &addr, v->at_address, 14);
            sb_printf(&def, "#ifndef %s\n#define %s %s%s)\n#endif\n", v->name, v->name, sb_str(&body), sb_str(&addr));
            if (!var_is_private(v))
            {
                sb_puts(&hbody, sb_str(&def));
            }
            else
            {
                put_line_directive(G, v->line);
                sb_puts(&c.sb, sb_str(&def));
            }
            sb_free(&body);
            sb_free(&addr);
            sb_free(&def);
            continue;
        }
        if (it->var->is_object)
        {
            /* Global object: static memory (small) or a pointer allocated at program start (big).
               It is constructed in <unit>_InitGlobals() and destroyed in <unit>_DoneGlobals();
               main calls both. */
            const VarDecl* v = it->var;
            int            big = is_big_global(G, v->cls);
            StrBuf         call = { NULL, 0, 0 };

            use_class(G, v->type->class_name);
            s.len = 0;
            sb_printf(&s, "%s%s%s %s", var_is_private(v) ? "static " : "", v->type->class_name,
                      big ? "*" : "", v->name);
            if (big)
            {
                sb_puts(&s, " = NULL");
            }
            put_line_directive(G, v->line);
            line(G, "%s;", sb_str(&s));
            if (!var_is_private(v))
            {
                sb_printf(&hbody, "extern %s%s %s;\n", v->type->class_name, big ? "*" : "", v->name);
            }

            if (big)
            {
                sb_printf(&inits, "    %s = (%s*)M_ALLOC_CHECKED(sizeof(%s));\n", v->name,
                          v->type->class_name, v->type->class_name);
            }
            put_ctor_name(&call, v->cls, v->ctor, "Construct");
            sb_printf(&call, "(%s%s", big ? "" : "&", v->name);
            for (j = 0; j < v->nctor_args; j++)
            {
                sb_puts(&call, ", ");
                ex_arg(G, &call, v->ctor, j, v->ctor_args[j]);
            }
            sb_printf(&inits, "    %s);\n", sb_str(&call));
            sb_free(&call);

            if (big)
            {
                sb_printf(&call, "    %s_Delete(%s);\n", v->cls->name, v->name);
                set_add(&dones, sb_str(&call));
            }
            else if (needs_destruct(G, v->cls))
            {
                sb_printf(&call, "    %s_Destruct(&%s);\n", v->cls->name, v->name);
                set_add(&dones, sb_str(&call));
            }
            sb_free(&call);
            continue;
        }
        if (it->var->is_array && is_heap_array(G, it->var, 1))
        {
            /* big global array: a pointer, allocated and filled in <unit>_InitGlobals, freed in DoneGlobals */
            const VarDecl* v = it->var;
            StrBuf         et = { NULL, 0, 0 };
            StrBuf         d  = { NULL, 0, 0 };

            note_heap_array(G, unit->filename, v);
            put_ctype(G, &et, v->type);
            s.len = 0;
            sb_printf(&s, "%s%s* %s = NULL", var_is_private(v) ? "static " : "", sb_str(&et), v->name);
            put_line_directive(G, v->line);
            line(G, "%s;", sb_str(&s));
            if (!var_is_private(v))
            {
                sb_printf(&hbody, "extern %s* %s;\n", sb_str(&et), v->name);
            }
            sb_printf(&inits, "    %s = (%s*)M_ALLOC_CHECKED(sizeof(%s) * %lld);\n", v->name, sb_str(&et),
                      sb_str(&et), v->array_len);
            if (v->has_init_list)
            {
                if (v->ninit < v->array_len)
                {
                    sb_printf(&inits, "    memset(%s, 0, sizeof(%s) * %lld);\n", v->name, sb_str(&et), v->array_len);
                }
                for (j = 0; j < v->ninit; j++)
                {
                    StrBuf el = { NULL, 0, 0 };
                    ex_to(G, &el, v->type, v->init_list[j], 2);
                    sb_printf(&inits, "    %s[%d] = %s;\n", v->name, j, sb_str(&el));
                    sb_free(&el);
                }
            }
            sb_printf(&d, "    M_FREE(%s);\n", v->name);
            set_add(&dones, sb_str(&d));
            sb_free(&d);
            sb_free(&et);
            continue;
        }
        s.len = 0;
        put_global_decl(G, &s, it->var, 0);
        if (it->var->init != NULL)
        {
            sb_puts(&s, " = ");
            ex(G, &s, it->var->init, 2);
        }
        else if (it->var->has_init_list)
        {
            sb_puts(&s, " = { ");
            for (j = 0; j < it->var->ninit; j++)
            {
                if (j > 0)
                {
                    sb_puts(&s, ", ");
                }
                ex(G, &s, it->var->init_list[j], 2);
            }
            sb_puts(&s, " }");
        }
        put_line_directive(G, it->var->line);
        line(G, "%s;", sb_str(&s));
        if (!var_is_private(it->var))
        {
            put_global_decl(G, &hbody, it->var, 1);
            sb_puts(&hbody, ";\n");
        }
    }
    if (c.sb.len > 0)
    {
        sb_putc(&c.sb, '\n');
    }

    /* static prototypes */
    for (i = 0; i < unit->nitems; i++)
    {
        const TopItem* it = unit->items[i];
        if (it->kind == TOP_FUNC && it->func->kind == FK_FUNCTION && is_static_func(it->func))
        {
            put_signature(G, &c.sb, it->func);
            sb_puts(&c.sb, ";\n");
            any_static_proto = 1;
        }
    }
    if (any_static_proto)
    {
        sb_putc(&c.sb, '\n');
    }

    /* functions */
    for (i = 0; i < unit->nitems; i++)
    {
        const TopItem* it = unit->items[i];
        if (it->kind != TOP_FUNC || it->func->kind != FK_FUNCTION)
        {
            continue;
        }
        if (!is_static_func(it->func) && !is_main_func(it->func))
        {
            put_signature(G, &hbody, it->func);
            sb_puts(&hbody, ";\n");
        }
        emit_function(G, it->func);
        sb_putc(&c.sb, '\n');
    }

    /* global objects: construct at program start, destroy at the end (reverse order) */
    if (inits.len > 0)
    {
        sb_printf(&hbody, "void %s_InitGlobals(void);\n", ug->cname);
        line(G, "void %s_InitGlobals(void)", ug->cname);
        line(G, "{");
        sb_puts(&c.sb, sb_str(&inits));
        line(G, "}");
        sb_putc(&c.sb, '\n');
    }
    if (dones.count > 0)
    {
        sb_printf(&hbody, "void %s_DoneGlobals(void);\n", ug->cname);
        line(G, "void %s_DoneGlobals(void)", ug->cname);
        line(G, "{");
        for (j = dones.count - 1; j >= 0; j--)
        {
            sb_puts(&c.sb, dones.items[j]);
        }
        line(G, "}");
        sb_putc(&c.sb, '\n');
    }

    /* header */
    if (ug->has_header)
    {
        guard = make_guard(ug->cname);
        put_banner(&file, unit->filename);
        sb_printf(&file, "#ifndef %s\n#define %s\n\n#include \"mlib.h\"\n#include \"mica_types.h\"\n\n", guard, guard);
        sb_puts(&file, sb_str(&hbody));
        sb_printf(&file, "\n#endif /* %s */\n", guard);
        sb_printf(&fname, "%s.h", ug->cname);
        add_file(G, sb_str(&fname), &file);
        free(guard);
        sb_free(&file);
        sb_free(&fname);
    }

    /* source */
    {
        StrBuf head = { NULL, 0, 0 };
        StrBuf hname = { NULL, 0, 0 };
        sb_printf(&hname, "%s.h", ug->cname);
        put_banner(&head, unit->filename);
        put_includes(&head, &c, ug->has_header ? sb_str(&hname) : "mlib.h", NULL);
        if (!ug->has_header)
        {
            sb_puts(&head, "#include \"mica_types.h\"\n");
        }
        put_critical_check(&head, &c);
        sb_putc(&head, '\n');
        sb_puts(&head, sb_str(&c.sb));
        sb_printf(&fname, "%s.c", ug->cname);
        add_file(G, sb_str(&fname), &head);
        sb_free(&head);
        sb_free(&hname);
        sb_free(&fname);
    }

    sb_free(&hbody);
    sb_free(&s);
    sb_free(&inits);
    set_free(&dones);
    out_free(&h);
    out_free(&c);
    free(G->src_path);
    G->src_path = NULL;
    G->out = NULL;
}

/* ======================================================================
   Files
   ====================================================================== */

static char* read_whole(const char* path)
{
    FILE*  f = fopen(path, "rb");
    long   size;
    char*  buf;
    size_t got;

    if (f == NULL)
    {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return NULL;
    }
    buf = (char*)xrealloc(NULL, (size_t)size + 1);
    got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static void make_dirs(const char* dir)
{
    char*  tmp = xstrdup(dir);
    size_t i;

    for (i = 1; tmp[i] != '\0'; i++)
    {
        if (tmp[i] == '/' || tmp[i] == '\\')
        {
            char saved = tmp[i];
            tmp[i] = '\0';
            if (tmp[i - 1] != ':')
            {
                MKDIR(tmp);
            }
            tmp[i] = saved;
        }
    }
    MKDIR(tmp);
    free(tmp);
}

/* Writes the file unless it already has exactly this content (or, with
   only_if_missing, unless it exists at all: used for the editable mlib.h). */
static void write_if_changed(Gen* G, const char* name, const char* content, int only_if_missing)
{
    size_t n    = strlen(G->outdir) + strlen(name) + 2;
    char*  path = (char*)xrealloc(NULL, n);
    char*  old;
    FILE*  f;

    snprintf(path, n, "%s/%s", G->outdir, name);
    old = read_whole(path);
    if (old != NULL)
    {
        int same = only_if_missing || strcmp(old, content) == 0;
        free(old);
        if (same)
        {
            free(path);
            return;
        }
    }
    f = fopen(path, "wb");
    if (f == NULL)
    {
        fprintf(stderr, "%s: error: cannot write file\n", path);
        G->errors++;
        free(path);
        return;
    }
    fwrite(content, 1, strlen(content), f);
    fclose(f);
    printf("wrote %s\n", path);
    free(path);
}

static char* base_name(const char* path)
{
    const char* start = path;
    const char* p;
    const char* dot = NULL;
    size_t      n;

    for (p = path; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            start = p + 1;
        }
    }
    for (p = start; *p != '\0'; p++)
    {
        if (*p == '.')
        {
            dot = p;
        }
    }
    n = (dot != NULL && dot != start) ? (size_t)(dot - start) : strlen(start);
    {
        char* r = (char*)xrealloc(NULL, n + 1);
        memcpy(r, start, n);
        r[n] = '\0';
        return r;
    }
}

static int name_taken(const Gen* G, const char* name, int upto_unit)
{
    int i;
    for (i = 0; i < G->nclasses; i++)
    {
        if (strcmp(G->classes[i].decl->name, name) == 0)
        {
            return 1;
        }
    }
    for (i = 0; i < upto_unit; i++)
    {
        if (G->ugen[i].has_code && strcmp(G->ugen[i].cname, name) == 0)
        {
            return 1;
        }
    }
    return strcmp(name, "mlib") == 0 || strcmp(name, "mica_types") == 0;
}

static void scan_function(Gen* G, const FuncDecl* f)
{
    if (f->body != NULL)
    {
        scan_stmt(G, f->body);
    }
}

/* The classes of the program, first declaration wins (as in the checker). */
static void gen_collect_classes(Gen* G, Unit** units, int nunits)
{
    int u, i;
    for (u = 0; u < nunits; u++)
    {
        for (i = 0; i < units[u]->nitems; i++)
        {
            const TopItem* it = units[u]->items[i];
            if (it->kind == TOP_CLASS && cg_by_name(G, it->cls->name) == NULL)
            {
                G->classes = (ClassGen*)grow(G->classes, &G->capclasses, G->nclasses, sizeof(ClassGen));
                memset(&G->classes[G->nclasses], 0, sizeof(ClassGen));
                G->classes[G->nclasses].decl     = it->cls;
                G->classes[G->nclasses].unit     = units[u];
                G->classes[G->nclasses].destruct = -1;
                G->nclasses++;
            }
        }
    }
}

/* ======================================================================
   Stack usage estimate
   ======================================================================
   frame(f)  = call overhead (or interrupt entry for a handler) + parameters + locals, where
               blocks that cannot be active at the same time share space
   depth(f)  = frame(f) + the deepest callee (functions, methods, and the constructors and
               destructors that object declarations, new and delete run), or an extern call
   worst     = depth(main) + the deepest interrupt handler(s)
   Heap-allocated big objects and arrays cost one pointer. What the C compiler really does
   (registers, padding, inlining) is not visible here, so this is an estimate. */

typedef struct StackNode
{
    FuncDecl*   f;
    const char* file;
    char        name[96];
    long        frame, params, locals, overhead;
    FuncDecl**  callees;
    int         ncallees, capcallees;
    long        extra;                 /* the most expensive extern call it makes */
    const char* extra_name;
    int         state;                 /* 0 new, 1 on the current path, 2 done */
    long        depth;
    int         next;                  /* callee on the worst path (index), or -1 */
    int         ends_in_extern;        /* the worst path ends in an extern call */
    int         recursive;
    char        cycle[200];            /* "a -> b -> a" */
} StackNode;

typedef struct StackCtx
{
    Gen*        G;
    StackNode*  nodes;
    int         n, cap;
    int         cur;                   /* node whose body is being scanned */
    int         path[256];             /* current DFS path, to describe a recursion */
    int         npath;
} StackCtx;

static int stk_index(const StackCtx* c, const FuncDecl* f)
{
    int i;
    for (i = 0; i < c->n; i++)
    {
        if (c->nodes[i].f == f)
        {
            return i;
        }
    }
    return -1;
}

static void stk_callee(StackCtx* c, FuncDecl* f)
{
    StackNode* n = &c->nodes[c->cur];
    int        i;

    if (f == NULL || f->body == NULL)
    {
        return;
    }
    for (i = 0; i < n->ncallees; i++)
    {
        if (n->callees[i] == f)
        {
            return;
        }
    }
    n->callees = (FuncDecl**)grow(n->callees, &n->capcallees, n->ncallees, sizeof(FuncDecl*));
    n->callees[n->ncallees++] = f;
}

/* creating or deleting an object runs its constructor and destructor and those of embedded objects */
static void stk_object_edges(StackCtx* c, ClassDecl* cd, FuncDecl* ctor)
{
    int i;
    stk_callee(c, ctor);
    stk_callee(c, cd->dtor);
    for (i = 0; i < cd->nmembers; i++)
    {
        const Member* m = cd->members[i];
        if (m->kind == MEM_FIELD && m->field->is_object && m->field->cls != NULL)
        {
            stk_object_edges(c, m->field->cls, m->field->ctor);
        }
    }
}

static void stk_expr(StackCtx* c, const Expr* e)
{
    int i;
    if (e == NULL)
    {
        return;
    }
    stk_expr(c, e->a);
    stk_expr(c, e->b);
    stk_expr(c, e->c);
    for (i = 0; i < e->nargs; i++)
    {
        stk_expr(c, e->args[i]);
    }
    if (e->kind == EX_CALL && e->func != NULL)
    {
        if (e->func->kind == FK_EXTERN)
        {
            StackNode* n = &c->nodes[c->cur];
            long cost = e->func->has_stack ? e->func->stack_bytes : (long)c->G->cfg->extern_stack;
            if (cost > n->extra || n->extra_name == NULL)
            {
                n->extra      = cost;
                n->extra_name = e->func->name;
            }
        }
        else
        {
            stk_callee(c, e->func);
        }
    }
    else if (e->kind == EX_NEW && e->owner != NULL)
    {
        stk_object_edges(c, e->owner, e->func);
    }
}

static void stk_stmt(StackCtx* c, const Stmt* s)
{
    int i, j;
    if (s == NULL)
    {
        return;
    }
    stk_expr(c, s->expr);
    stk_expr(c, s->step);
    stk_stmt(c, s->body);
    stk_stmt(c, s->else_body);
    stk_stmt(c, s->init);
    for (i = 0; i < s->nstmts; i++)
    {
        stk_stmt(c, s->stmts[i]);
    }
    for (i = 0; i < s->nsections; i++)
    {
        for (j = 0; j < s->sections[i]->nlabels; j++)
        {
            stk_expr(c, s->sections[i]->labels[j]);
        }
        for (j = 0; j < s->sections[i]->nstmts; j++)
        {
            stk_stmt(c, s->sections[i]->stmts[j]);
        }
    }
    if (s->var != NULL)
    {
        const VarDecl* v = s->var;
        stk_expr(c, v->array_size);
        stk_expr(c, v->init);
        for (i = 0; i < v->ninit; i++)
        {
            stk_expr(c, v->init_list[i]);
        }
        for (i = 0; i < v->nctor_args; i++)
        {
            stk_expr(c, v->ctor_args[i]);
        }
        if (v->is_object && v->cls != NULL && v->at_address == NULL)
        {
            stk_object_edges(c, v->cls, v->ctor);
        }
    }
    if (s->kind == ST_DELETE && s->expr != NULL && s->expr->sem_type != NULL &&
        s->expr->sem_type->base == BT_CLASS)
    {
        ClassGen* cg = cg_by_name(c->G, s->expr->sem_type->class_name);
        if (cg != NULL)
        {
            stk_object_edges(c, cg->decl, NULL);
        }
    }
}

static long stk_var_bytes(Gen* G, const VarDecl* v)
{
    long sz = 1;
    int  al = 1;

    if (v->is_object && v->cls != NULL)
    {
        return is_big_stack(G, v->cls) ? (long)G->cfg->pointer_size : class_size(G, v->cls);
    }
    if (v->is_array)
    {
        return is_heap_array(G, v, 0) ? (long)G->cfg->pointer_size : array_bytes(G, v);
    }
    scalar_size(G, v->type, &sz, &al);
    return sz;
}

/* Bytes the locals of a statement need at the same time. Variables of a block stay alive while the
   nested statements run; sibling blocks, the two branches of an if, and switch sections do not
   overlap, so only the largest of them counts. */
static long stk_stmt_bytes(Gen* G, const Stmt* s)
{
    long own = 0;
    long nested = 0;
    int  i, j;

    if (s == NULL)
    {
        return 0;
    }
    switch (s->kind)
    {
    case ST_VAR:
        return stk_var_bytes(G, s->var);
    case ST_BLOCK:
        for (i = 0; i < s->nstmts; i++)
        {
            if (s->stmts[i]->kind == ST_VAR)
            {
                own += stk_var_bytes(G, s->stmts[i]->var);
            }
            else
            {
                long b = stk_stmt_bytes(G, s->stmts[i]);
                if (b > nested) { nested = b; }
            }
        }
        return own + nested;
    case ST_IF:
    {
        long a = stk_stmt_bytes(G, s->body);
        long b = stk_stmt_bytes(G, s->else_body);
        return a > b ? a : b;
    }
    case ST_WHILE: case ST_DO: case ST_CRITICAL:
        return stk_stmt_bytes(G, s->body);
    case ST_FOR:
        return (s->init != NULL ? stk_stmt_bytes(G, s->init) : 0) + stk_stmt_bytes(G, s->body);
    case ST_SWITCH:
        for (i = 0; i < s->nsections; i++)
        {
            long sec_own = 0;
            long sec_nested = 0;
            for (j = 0; j < s->sections[i]->nstmts; j++)
            {
                const Stmt* st = s->sections[i]->stmts[j];
                if (st->kind == ST_VAR)
                {
                    sec_own += stk_var_bytes(G, st->var);
                }
                else
                {
                    long b = stk_stmt_bytes(G, st);
                    if (b > sec_nested) { sec_nested = b; }
                }
            }
            if (sec_own + sec_nested > nested) { nested = sec_own + sec_nested; }
        }
        return nested;
    default:
        return 0;
    }
}

static void stk_add_node(StackCtx* c, FuncDecl* f, const char* file)
{
    StackNode* n;
    int        i;
    long       sz;
    int        al;

    if (f->body == NULL || stk_index(c, f) >= 0)
    {
        return;
    }
    c->nodes = (StackNode*)grow(c->nodes, &c->cap, c->n, sizeof(StackNode));
    n = &c->nodes[c->n++];
    memset(n, 0, sizeof *n);
    n->f    = f;
    n->file = file;
    n->next = -1;
    switch (f->kind)
    {
    case FK_METHOD: snprintf(n->name, sizeof n->name, "%s.%s", f->owner->name, f->name); break;
    case FK_CTOR:   snprintf(n->name, sizeof n->name, "%s.ctor", f->owner->name);        break;
    case FK_DTOR:   snprintf(n->name, sizeof n->name, "%s.dtor", f->owner->name);        break;
    default:        snprintf(n->name, sizeof n->name, "%s", f->name);                    break;
    }
    n->overhead = f->is_interrupt ? c->G->cfg->interrupt_overhead : c->G->cfg->call_overhead;
    if (f->owner != NULL && f->kind != FK_FUNCTION)
    {
        n->params += c->G->cfg->pointer_size;                      /* self */
    }
    for (i = 0; i < f->nparams; i++)
    {
        if (f->params[i]->is_array)
        {
            n->params += c->G->cfg->pointer_size;
        }
        else
        {
            scalar_size(c->G, f->params[i]->type, &sz, &al);
            n->params += sz;
        }
    }
    n->locals = stk_stmt_bytes(c->G, f->body);
    n->frame  = n->overhead + n->params + n->locals;
}

static long stk_depth(StackCtx* c, int idx)
{
    StackNode* n = &c->nodes[idx];
    long       best = 0;
    int        best_next = -1;
    int        via_extern = 0;
    int        i;

    if (n->state == 2)
    {
        return n->depth;
    }
    n->state = 1;
    if (c->npath < 256)
    {
        c->path[c->npath++] = idx;
    }
    for (i = 0; i < n->ncallees; i++)
    {
        int j = stk_index(c, n->callees[i]);
        long d;

        if (j < 0)
        {
            continue;
        }
        if (c->nodes[j].state == 1)
        {
            /* the callee is already on the path: recursion. Describe the cycle once. */
            if (!n->recursive)
            {
                int  k, start = 0;
                char text[200];
                size_t len = 0;
                for (k = 0; k < c->npath; k++)
                {
                    if (c->path[k] == j) { start = k; }
                }
                text[0] = '\0';
                for (k = start; k < c->npath && len + 40 < sizeof text; k++)
                {
                    len += (size_t)snprintf(text + len, sizeof text - len, "%s%s", k > start ? " -> " : "",
                                            c->nodes[c->path[k]].name);
                }
                snprintf(n->cycle, sizeof n->cycle, "%s -> %s", text, c->nodes[j].name);
            }
            n->recursive = 1;
            continue;
        }
        d = stk_depth(c, j);
        if (d > best)
        {
            best = d;
            best_next = j;
            via_extern = 0;
        }
    }
    if (n->extra > best)
    {
        best = n->extra;
        best_next = -1;
        via_extern = 1;
    }
    n->depth          = n->frame + best;
    n->next           = best_next;
    n->ends_in_extern = via_extern;
    n->state          = 2;
    c->npath--;
    return n->depth;
}

static void stk_path_text(const StackCtx* c, int idx, char* out, size_t size)
{
    size_t len = 0;
    int    guard = 0;

    out[0] = '\0';
    while (idx >= 0 && guard++ < 64 && len + 48 < size)
    {
        const StackNode* n = &c->nodes[idx];
        len += (size_t)snprintf(out + len, size - len, "%s%s (%ld)", len > 0 ? " -> " : "", n->name, n->frame);
        if (n->next >= 0)
        {
            idx = n->next;
        }
        else
        {
            if (n->ends_in_extern)
            {
                snprintf(out + len, size - len, " -> %s [extern] (%ld)", n->extra_name, n->extra);
            }
            break;
        }
    }
}

int stack_analyze(Session* sess, Unit** units, int nunits, const MicaConfig* cfg)
{
    Gen        G;
    StackCtx   c;
    int        u, i, j;
    int        main_idx = -1;
    int        errors = 0;
    int        isr[64];
    int        nisr = 0;
    long       main_depth = 0;
    long       isr_sum = 0;
    long       worst;
    int        take;

    if (!cfg->stack_report && cfg->stack_size <= 0)
    {
        return 0;
    }
    memset(&G, 0, sizeof G);
    memset(&c, 0, sizeof c);
    G.cfg = cfg;
    c.G   = &G;
    gen_collect_classes(&G, units, nunits);

    /* one node per function body: free functions and the members of every class */
    for (u = 0; u < nunits; u++)
    {
        for (i = 0; i < units[u]->nitems; i++)
        {
            const TopItem* it = units[u]->items[i];
            if (it->kind == TOP_FUNC && it->func->kind == FK_FUNCTION)
            {
                stk_add_node(&c, it->func, units[u]->filename);
            }
            else if (it->kind == TOP_CLASS)
            {
                ClassGen* cg = cg_by_decl(&G, it->cls);
                if (cg != NULL && cg->decl == it->cls)
                {
                    for (j = 0; j < it->cls->nmembers; j++)
                    {
                        if (it->cls->members[j]->kind == MEM_FUNC)
                        {
                            stk_add_node(&c, it->cls->members[j]->func, units[u]->filename);
                        }
                    }
                }
            }
        }
    }

    /* calls made by each body */
    for (i = 0; i < c.n; i++)
    {
        c.cur = i;
        stk_stmt(&c, c.nodes[i].f->body);
        if (c.nodes[i].f->kind == FK_FUNCTION && strcmp(c.nodes[i].f->name, "main") == 0)
        {
            main_idx = i;
        }
        if (c.nodes[i].f->is_interrupt && nisr < 64)
        {
            isr[nisr++] = i;
        }
    }
    /* global objects are constructed before main and destroyed after it */
    if (main_idx >= 0)
    {
        c.cur = main_idx;
        for (u = 0; u < nunits; u++)
        {
            for (i = 0; i < units[u]->nitems; i++)
            {
                const TopItem* it = units[u]->items[i];
                if (it->kind == TOP_VAR && it->var->is_object && it->var->cls != NULL && it->var->at_address == NULL)
                {
                    stk_object_edges(&c, it->var->cls, it->var->ctor);
                }
            }
        }
    }

    for (i = 0; i < c.n; i++)
    {
        stk_depth(&c, i);
    }

    if (main_idx >= 0)
    {
        main_depth = c.nodes[main_idx].depth;
    }
    /* the deepest 'interrupt_nesting' handlers can be active at the same time */
    for (i = 0; i < nisr; i++)                               /* sort, deepest first */
    {
        for (j = i + 1; j < nisr; j++)
        {
            if (c.nodes[isr[j]].depth > c.nodes[isr[i]].depth)
            {
                int t = isr[i]; isr[i] = isr[j]; isr[j] = t;
            }
        }
    }
    take = nisr < cfg->interrupt_nesting ? nisr : cfg->interrupt_nesting;
    for (i = 0; i < take; i++)
    {
        isr_sum += c.nodes[isr[i]].depth;
    }
    worst = main_depth + isr_sum;

    if (cfg->stack_report)
    {
        char path[512];
        printf("stack usage estimate, in bytes (Mica cannot see what the C compiler does: treat it as a guide)\n");
        printf("  call overhead %d, interrupt entry %d, extern call %d, interrupt nesting %d\n",
               cfg->call_overhead, cfg->interrupt_overhead, cfg->extern_stack, cfg->interrupt_nesting);
        if (main_idx >= 0)
        {
            stk_path_text(&c, main_idx, path, sizeof path);
            printf("  main: %ld\n      %s\n", main_depth, path);
        }
        else
        {
            printf("  (no main function)\n");
        }
        for (i = 0; i < nisr; i++)
        {
            stk_path_text(&c, isr[i], path, sizeof path);
            printf("  interrupt %s: %ld%s\n      %s\n", c.nodes[isr[i]].name, c.nodes[isr[i]].depth,
                   i < take ? "" : "   (not counted: only the deepest handlers are active together)", path);
        }
        if (nisr > 0)
        {
            printf("  worst case: main %ld + %d interrupt handler%s %ld = %ld\n", main_depth, take,
                   take == 1 ? "" : "s", isr_sum, worst);
        }
        else
        {
            printf("  worst case: %ld\n", worst);
        }
        if (cfg->stack_size > 0)
        {
            printf("  stack_size %ld: %s (%ld bytes %s)\n", cfg->stack_size,
                   worst <= cfg->stack_size ? "fits" : "TOO SMALL",
                   worst <= cfg->stack_size ? cfg->stack_size - worst : worst - cfg->stack_size,
                   worst <= cfg->stack_size ? "to spare" : "over");
        }
        else
        {
            printf("  stack_size: not set (add 'stack_size = N' to mica.cfg to have it checked)\n");
        }
        printf("  frames (overhead + parameters + locals):\n");
        for (i = 0; i < c.n; i++)
        {
            printf("      %-24s %4ld = %ld + %ld + %ld\n", c.nodes[i].name, c.nodes[i].frame, c.nodes[i].overhead,
                   c.nodes[i].params, c.nodes[i].locals);
        }
        for (i = 0; i < c.n; i++)
        {
            if (c.nodes[i].recursive)
            {
                printf("  recursion: %s (its depth cannot be bounded; the figures above count it once)\n",
                       c.nodes[i].cycle);
            }
        }
    }

    if (cfg->stack_size > 0)
    {
        const StackNode* at = main_idx >= 0 ? &c.nodes[main_idx] : (nisr > 0 ? &c.nodes[isr[0]] : NULL);

        for (i = 0; i < c.n; i++)
        {
            if (c.nodes[i].recursive)
            {
                fprintf(stderr, "%s(%d,%d): error: recursion (%s): the stack use cannot be bounded, so it cannot "
                                "be checked against stack_size\n", c.nodes[i].file, c.nodes[i].f->line,
                        c.nodes[i].f->column, c.nodes[i].cycle);
                errors++;
            }
        }
        if (at != NULL && worst > cfg->stack_size)
        {
            fprintf(stderr, "%s(%d,%d): error: estimated worst-case stack use is %ld bytes (main %ld + %d "
                            "interrupt handler%s %ld), over stack_size = %ld\n", at->file, at->f->line,
                    at->f->column, worst, main_depth, take, take == 1 ? "" : "s", isr_sum, cfg->stack_size);
            errors++;
        }
    }

    for (i = 0; i < c.n; i++)
    {
        free(c.nodes[i].callees);
    }
    free(c.nodes);
    free(G.classes);
    sess->error_count += errors;
    return errors;
}

static const char* const kMlib =
    "/* mlib.h - common definitions for code generated by Mica.\n"
    "   Mica writes this file only if it does not exist, so you can edit it:\n"
    "   change M_ALLOC/M_FREE to use your own allocator, add project includes, ... */\n"
    "#ifndef MLIB_H\n"
    "#define MLIB_H\n"
    "\n"
    "#define MICA_MLIB_VERSION 5\n"
    "\n"
    "#include <stdint.h>\n"
    "#include <stdbool.h>\n"
    "#include <stddef.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
    "\n"
    "/* Heap allocation used by 'new' and 'delete', and for big objects and arrays.\n"
    "   Replace them here, or from the build: -DM_ALLOC=my_alloc -DM_FREE=my_free */\n"
    "#ifndef M_ALLOC\n"
    "#define M_ALLOC(size)  malloc(size)\n"
    "#endif\n"
    "#ifndef M_FREE\n"
    "#define M_FREE(ptr)    free(ptr)\n"
    "#endif\n"
    "\n"
    "/* What to do when the heap is exhausted while Mica allocates a big object for you\n"
    "   (stack_object_limit / global_object_limit in mica.cfg). It must not return:\n"
    "   replace abort() with your own handler (halt, log and reset, ...).\n"
    "   An explicit 'new' still returns NULL for you to check. */\n"
    "#ifndef M_ALLOC_FAILED\n"
    "#define M_ALLOC_FAILED(size)  abort()\n"
    "#endif\n"
    "\n"
    "static inline void* mica_alloc_checked(size_t size)\n"
    "{\n"
    "    void* p = M_ALLOC(size);\n"
    "    if (p == NULL)\n"
    "    {\n"
    "        M_ALLOC_FAILED(size);\n"
    "    }\n"
    "    return p;\n"
    "}\n"
    "#define M_ALLOC_CHECKED(size)  mica_alloc_checked(size)\n"
    "\n"
    "/* Marks an interrupt handler ('interrupt void Name() { ... }'): Mica writes\n"
    "   M_INTERRUPT(Name) in front of the function and its prototype. Define it for your\n"
    "   compiler, here or with -D. Examples:\n"
    "     ARM Cortex-M (GCC, Clang, Keil, IAR): handlers are plain functions named like the\n"
    "       vector table entry (SysTick_Handler, TIM2_IRQHandler, ...): nothing to define\n"
    "     GCC for AVR, name the handler __vector_N:\n"
    "       #define M_INTERRUPT(name)  __attribute__((signal, used, externally_visible))\n"
    "   See your compiler's manual for other targets. */\n"
    "#ifndef M_INTERRUPT\n"
    "#define M_INTERRUPT(name)\n"
    "#endif\n"
    "\n"
    "/* Critical sections: 'critical { ... }' switches interrupts off for its body and puts the\n"
    "   previous state back on every way out (end, return, break, continue). A program that\n"
    "   uses it MUST define the two macros for its target, here or with -D (the build stops\n"
    "   with an #error otherwise). M_CRITICAL_ENTER(state) declares and fills the variable\n"
    "   'state'; M_CRITICAL_EXIT(state) restores it. Examples:\n"
    "     ARM Cortex-M (CMSIS):\n"
    "       #define M_CRITICAL_ENTER(s)  uint32_t s = __get_PRIMASK(); __disable_irq()\n"
    "       #define M_CRITICAL_EXIT(s)   __set_PRIMASK(s)\n"
    "     GCC AVR:\n"
    "       #define M_CRITICAL_ENTER(s)  uint8_t s = SREG; cli()\n"
    "       #define M_CRITICAL_EXIT(s)   SREG = s\n"
    "     A PC build for testing, where there are no interrupts:\n"
    "       #define M_CRITICAL_ENTER(s)  ((void)0)\n"
    "       #define M_CRITICAL_EXIT(s)   ((void)0)  */\n"
    "\n"
    "/* compile-time check: Mica uses it to confirm its estimate of a class size */\n"
    "#define M_STATIC_ASSERT(cond, name)  typedef char name[(cond) ? 1 : -1]\n"
    "\n"
    "/* Mica's 'char' is the same as 'uint8', so plain C 'char' must be unsigned.\n"
    "   Compile with  -funsigned-char  (GCC/Clang)  or  /J  (Visual Studio). */\n"
    "typedef char mica_char_must_be_unsigned[((char)-1 > 0) ? 1 : -1];\n"
    "\n"
    "#endif /* MLIB_H */\n";

/* mlib.h is the user's to edit, so it is only written when missing. An older template
   (without the current version marker) is left alone and the new one goes to mlib.h.new. */
static void write_mlib(Gen* G)
{
    size_t n    = strlen(G->outdir) + 16;
    char*  path = (char*)xrealloc(NULL, n);
    char*  old;

    snprintf(path, n, "%s/mlib.h", G->outdir);
    old = read_whole(path);
    if (old == NULL)
    {
        write_if_changed(G, "mlib.h", kMlib, 0);
    }
    else if (strstr(old, "MICA_MLIB_VERSION 5") == NULL)
    {
        write_if_changed(G, "mlib.h.new", kMlib, 0);
        fprintf(stderr, "mica: warning: %s is from an older Mica and was not changed. The new version is in "
                        "mlib.h.new: merge it (M_ALLOC_FAILED, M_ALLOC_CHECKED, M_STATIC_ASSERT, M_INTERRUPT, M_CRITICAL_ENTER/EXIT)\n", path);
    }
    free(old);
    free(path);
}

int codegen_generate(Session* sess, Unit** units, int nunits, const char* outdir, int line_directives,
                     const MicaConfig* cfg)
{
    Gen        G;
    int        u, i;
    StrBuf     types = { NULL, 0, 0 };
    MicaConfig defaults;

    if (cfg == NULL)
    {
        config_defaults(&defaults);
        cfg = &defaults;
    }
    memset(&G, 0, sizeof G);
    G.cfg = cfg;
    G.line_directives = line_directives;
    G.sess   = sess;
    G.units  = units;
    G.nunits = nunits;
    G.outdir = outdir != NULL ? outdir : "out";
    G.ugen   = (UnitGen*)xrealloc(NULL, (size_t)(nunits > 0 ? nunits : 1) * sizeof(UnitGen));
    memset(G.ugen, 0, (size_t)(nunits > 0 ? nunits : 1) * sizeof(UnitGen));

    /* 1. classes (first declaration wins, as in the checker) */
    gen_collect_classes(&G, units, nunits);

    /* 2. source units: what do they contain, and how are their files named? */
    for (u = 0; u < nunits; u++)
    {
        UnitGen* ug = &G.ugen[u];
        ug->unit = units[u];
        for (i = 0; i < units[u]->nitems; i++)
        {
            const TopItem* it = units[u]->items[i];
            if ((it->kind == TOP_FUNC && it->func->kind == FK_FUNCTION) || it->kind == TOP_VAR)
            {
                const void* decl = it->kind == TOP_VAR ? (const void*)it->var : (const void*)it->func;
                ug->has_code = 1;
                G.dmap = (DeclUnit*)grow(G.dmap, &G.capdmap, G.ndmap, sizeof(DeclUnit));
                G.dmap[G.ndmap].decl = decl;
                G.dmap[G.ndmap].unit = u;
                G.ndmap++;
                if (it->kind == TOP_VAR ? !var_is_private(it->var)
                                        : (!is_static_func(it->func) && !is_main_func(it->func)))
                {
                    ug->has_header = 1;
                }
                if (it->kind == TOP_VAR && it->var->is_array && is_heap_array(&G, it->var, 1))
                {
                    ug->init_globals = 1;          /* a big global array is allocated in InitGlobals */
                    ug->done_globals = 1;
                    ug->has_header   = 1;
                }
                if (it->kind == TOP_VAR && it->var->is_object && it->var->cls != NULL &&
                    it->var->at_address == NULL)
                {
                    /* global objects need <unit>_InitGlobals(), which main calls through the header */
                    ug->init_globals = 1;
                    ug->has_header   = 1;
                    if (is_big_global(&G, it->var->cls) || needs_destruct(&G, it->var->cls))
                    {
                        ug->done_globals = 1;
                    }
                }
            }
        }
        if (ug->has_code)
        {
            char* base = base_name(units[u]->filename);
            while (name_taken(&G, base, u))
            {
                char* longer = (char*)xrealloc(NULL, strlen(base) + 6);
                sprintf(longer, "%s_unit", base);
                free(base);
                base = longer;
            }
            ug->cname = base;
        }
    }

    /* 3. which 'new' / 'delete' are used anywhere? */
    for (u = 0; u < nunits; u++)
    {
        for (i = 0; i < units[u]->nitems; i++)
        {
            const TopItem* it = units[u]->items[i];
            if (it->kind == TOP_FUNC)
            {
                scan_function(&G, it->func);
            }
            else if (it->kind == TOP_VAR)
            {
                scan_var(&G, it->var);
                if (it->var->is_object && it->var->cls != NULL && it->var->at_address == NULL)
                {
                    ClassGen* gg = cg_by_decl(&G, it->var->cls);
                    if (gg != NULL)
                    {
                        gg->used_global = 1;
                        if (is_big_global(&G, gg->decl))
                        {
                            mark_delete(&G, gg->decl);      /* freed with Foo_Delete at program end */
                        }
                    }
                }
            }
            else
            {
                int j;
                for (j = 0; j < it->cls->nmembers; j++)
                {
                    if (it->cls->members[j]->kind == MEM_FUNC)
                    {
                        scan_function(&G, it->cls->members[j]->func);
                    }
                }
            }
        }
    }

    /* what did the size limits decide? (--verbose) */
    if (cfg->verbose && (cfg->stack_limit > 0 || cfg->global_limit > 0))
    {
        printf("size limits (pointer size %d): local objects ", cfg->pointer_size);
        if (cfg->stack_limit > 0) { printf("over %ld bytes use the heap", cfg->stack_limit); }
        else                      { printf("never use the heap"); }
        printf("; global objects ");
        if (cfg->global_limit > 0) { printf("over %ld bytes use the heap\n", cfg->global_limit); }
        else                       { printf("never use the heap\n"); }
        for (i = 0; i < G.nclasses; i++)
        {
            printf("  class %-20s about %5ld bytes   locals: %-6s globals: %s\n", G.classes[i].decl->name,
                   class_size(&G, G.classes[i].decl),
                   is_big_stack(&G, G.classes[i].decl) ? "heap" : "stack",
                   is_big_global(&G, G.classes[i].decl) ? "heap" : "static");
        }
    }

    /* 4. generate */
    for (i = 0; i < G.nclasses; i++)
    {
        gen_class(&G, &G.classes[i]);
    }
    for (u = 0; u < nunits; u++)
    {
        if (G.ugen[u].has_code)
        {
            gen_unit(&G, u);
        }
    }

    /* 5. shared files */
    put_banner(&types, "all sources");
    sb_puts(&types, "#ifndef MICA_TYPES_H\n#define MICA_TYPES_H\n\n/* forward declarations of every class, so headers can refer to each other */\n");
    for (i = 0; i < G.nclasses; i++)
    {
        sb_printf(&types, "typedef struct %s_T %s;\n", G.classes[i].decl->name, G.classes[i].decl->name);
    }
    sb_puts(&types, "\n#endif /* MICA_TYPES_H */\n");
    add_file(&G, "mica_types.h", &types);
    sb_free(&types);

    /* 6. write, creating the output folder first */
    if (G.errors == 0)
    {
        make_dirs(G.outdir);
        write_mlib(&G);
        for (i = 0; i < G.nfiles; i++)
        {
            write_if_changed(&G, G.files[i].name, G.files[i].content, 0);
        }
    }

    /* cleanup */
    for (i = 0; i < G.nfiles; i++)
    {
        free(G.files[i].name);
        free(G.files[i].content);
    }
    for (u = 0; u < nunits; u++)
    {
        free(G.ugen[u].cname);
    }
    free(G.files);
    free(G.ugen);
    free(G.classes);
    free(G.dmap);
    free(G.news);
    free(G.dels);
    free(G.cleanups);
    free(G.scopes);
    free((void*)G.uparams);
    sess->error_count += G.errors;
    return G.errors;
}
