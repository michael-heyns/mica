/* ast.h - syntax tree for Mica (mirrors GRAMMAR.ebnf).
   All nodes and strings are allocated from the Session arena. Identifier and
   literal text is copied, so the tree does not depend on the source buffers.

   Fields marked "sema" are filled in by the semantic checker (sema.c) and are
   what the C generator will use. */
#ifndef MICA_AST_H
#define MICA_AST_H

#include <stdio.h>

#include "token.h"

typedef struct TypeRef   TypeRef;
typedef struct Expr      Expr;
typedef struct Stmt      Stmt;
typedef struct VarDecl   VarDecl;
typedef struct Param     Param;
typedef struct FuncDecl  FuncDecl;
typedef struct ClassDecl ClassDecl;

typedef enum Access
{
    ACC_PRIVATE = 0,
    ACC_PUBLIC
} Access;

/* ---- types ------------------------------------------------------------ */

/* The order of the first 13 values must match TOK_KW_VOID..TOK_KW_UINT64.
   BT_NULL and BT_FUNC only appear as expression types (sema). */
typedef enum BaseKind
{
    BT_VOID, BT_BOOL, BT_FLOAT, BT_CHAR, BT_INT,
    BT_INT8, BT_UINT8, BT_INT16, BT_UINT16,
    BT_INT32, BT_UINT32, BT_INT64, BT_UINT64,
    BT_CLASS,
    BT_NULL,      /* the type of 'null' */
    BT_FUNC       /* a function name that has not been called yet */
} BaseKind;

struct TypeRef
{
    BaseKind    base;
    const char* class_name;   /* only for BT_CLASS */
    int         is_const;     /* applies to the base type ('const char*' = pointer to const char) */
    int         is_volatile;  /* same for 'volatile': hardware registers, never cached by the C compiler */
    int         pointers;     /* number of '*' */
    int         line, column;
    int         is_array_value;   /* sema: an array that has decayed to a pointer */
};

/* ---- expressions --------------------------------------------------------- */

typedef enum ExprKind
{
    EX_INT, EX_FLOAT, EX_CHAR, EX_STRING,   /* text = spelling as written */
    EX_BOOL,                                /* text = "true" / "false" */
    EX_NULL,
    EX_THIS,
    EX_IDENT,                               /* text = name */
    EX_UNARY,                               /* op, a   (prefix: + - ! ~ ++ -- & *) */
    EX_POSTFIX,                             /* op, a   (++ --) */
    EX_BINARY,                              /* op, a, b */
    EX_ASSIGN,                              /* op, a = target, b = value */
    EX_COND,                                /* a ? b : c */
    EX_CALL,                                /* a = callee, args */
    EX_INDEX,                               /* a[b] */
    EX_MEMBER,                              /* a.text */
    EX_CAST,                                /* (type) a */
    EX_SIZEOF,                              /* sizeof(type) or sizeof(a) */
    EX_NEW                                  /* new text(args)  -> heap object */
} ExprKind;

/* What an identifier or member name refers to (sema). */
typedef enum SymKind
{
    SYM_NONE,
    SYM_LOCAL,     /* local variable: var */
    SYM_PARAM,     /* parameter: param */
    SYM_GLOBAL,    /* global variable: var */
    SYM_FIELD,     /* field: var, owner (implicit_this if written without 'this.') */
    SYM_FUNC,      /* free or extern function: func */
    SYM_METHOD     /* method: func, owner (implicit_this if unqualified) */
} SymKind;

struct Expr
{
    ExprKind    kind;
    int         line, column;
    TokenKind   op;
    const char* text;
    Expr*       a;
    Expr*       b;
    Expr*       c;
    TypeRef*    type;          /* cast / sizeof / (parser) */
    Expr**      args;
    int         nargs;

    /* sema */
    TypeRef*    sem_type;      /* type of the value; NULL if there was an error */
    int         is_lvalue;
    int         has_const;     /* integer constant known at compile time */
    long long   const_value;
    SymKind     sym;
    VarDecl*    var;
    Param*      param;
    FuncDecl*   func;          /* resolved function / method / constructor */
    ClassDecl*  owner;         /* class that owns the field/method/constructor */
    int         implicit_this; /* 'x' meant 'this.x' */
    int         via_pointer;   /* EX_MEMBER: the base is a pointer ('->' in C) */
};

/* ---- statements and declarations ----------------------------------------- */

struct VarDecl
{
    Access      access;            /* for fields and globals */
    int         access_explicit;
    TypeRef*    type;
    const char* name;
    int         line, column;

    int         is_array;
    Expr*       array_size;        /* NULL if size comes from the initialiser */
    Expr*       at_address;        /* 'volatile uint32 reg at 0x40020014;' - a register, no storage */

    Expr*       init;              /* 'int x = 5;' */
    Expr**      init_list;         /* '{1, 2, 3}' */
    int         ninit;
    int         has_init_list;

    int         is_object;         /* 'MyClass a(args);' - constructed in place */
    Expr**      ctor_args;
    int         nctor_args;

    int         cg_export;         /* codegen: a 'private' global that class code of its file uses */

    /* sema */
    int         isr_shared;        /* a global that code running in an interrupt handler modifies */
    const FuncDecl* isr_writer;    /* ... the first handler found that does */
    ClassDecl*  owner;             /* class this field belongs to, or NULL */
    ClassDecl*  cls;               /* is_object: the class of the object */
    FuncDecl*   ctor;              /* is_object: constructor chosen (NULL = none declared) */
    long long   array_len;
};

typedef enum StmtKind
{
    ST_BLOCK, ST_VAR, ST_IF, ST_WHILE, ST_DO, ST_FOR, ST_SWITCH,
    ST_RETURN, ST_BREAK, ST_CONTINUE, ST_DELETE, ST_EXPR, ST_EMPTY,
    ST_CRITICAL                /* critical { ... }: interrupts are off inside (the block is in 'body') */
} StmtKind;

/* One group of labels and the statements that follow them:
   'case 1: case 2: ... default: ...' */
typedef struct SwitchSection
{
    int     line, column;
    Expr**  labels;        /* the 'case' value expressions */
    int     nlabels;
    int     has_default;   /* 'default:' is one of the labels */
    Stmt**  stmts;
    int     nstmts;
} SwitchSection;

struct Stmt
{
    StmtKind  kind;
    int       line, column;
    Stmt**    stmts;       /* ST_BLOCK */
    int       nstmts;
    Expr*     expr;        /* condition / return value / delete target / expression */
    Stmt*     body;        /* if-then, loop body */
    Stmt*     else_body;
    Stmt*     init;        /* ST_FOR: ST_VAR or ST_EXPR or NULL */
    Expr*     step;        /* ST_FOR */
    VarDecl*  var;         /* ST_VAR */
    SwitchSection** sections;   /* ST_SWITCH (the value is in 'expr') */
    int       nsections;
};

struct Param
{
    TypeRef*    type;
    const char* name;      /* may be NULL in extern declarations */
    int         is_array;
    Expr*       array_size;
    int         line, column;
};

typedef enum FuncKind
{
    FK_FUNCTION, FK_METHOD, FK_CTOR, FK_DTOR, FK_EXTERN
} FuncKind;

struct FuncDecl
{
    FuncKind    kind;
    Access      access;
    int         access_explicit;
    TypeRef*    ret;           /* NULL for constructors and destructors */
    const char* name;
    Param**     params;
    int         nparams;
    int         variadic;      /* extern only */
    Stmt*       body;          /* NULL for extern */
    const char* header;        /* extern: header to #include, or NULL */
    int         line, column;

    int         is_interrupt;  /* 'interrupt void Name() { }': called by the hardware, never by code */
    int         has_stack;     /* extern only: 'stack N' says how many bytes a call uses */
    long        stack_bytes;
    int         cg_export;     /* codegen: a 'private' function that class code of its file calls */

    /* sema */
    ClassDecl*  owner;         /* for methods, constructors, destructors */
    int         isr_reachable; /* runs (directly or through calls) inside an interrupt handler */
    const FuncDecl* isr_root;  /* ... the first handler found that reaches it */
};

typedef enum MemberKind { MEM_FIELD, MEM_FUNC } MemberKind;

typedef struct Member
{
    MemberKind kind;
    VarDecl*   field;
    FuncDecl*  func;
} Member;

struct ClassDecl
{
    Access      access;
    int         access_explicit;
    const char* name;
    Member**    members;
    int         nmembers;
    int         line, column;

    /* sema */
    FuncDecl**  ctors;         /* all constructors (may be empty: implicit default) */
    int         nctors;
    FuncDecl*   dtor;          /* NULL if none declared */
};

typedef enum TopKind { TOP_CLASS, TOP_FUNC, TOP_VAR } TopKind;

typedef struct TopItem
{
    TopKind    kind;
    ClassDecl* cls;
    FuncDecl*  func;      /* functions and extern declarations */
    VarDecl*   var;
} TopItem;

typedef struct Unit
{
    const char* filename;
    TopItem**   items;
    int         nitems;
} Unit;

/* ---- printing (for --dump-ast / --dump-typed and tests) -------------------- */

/* show_types: append ":type" to every checked expression (needs sema). */
void ast_dump_unit(FILE* out, const Unit* unit, int show_types);

#endif /* MICA_AST_H */
