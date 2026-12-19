/* token.h - token kinds for the Mica language (see GRAMMAR.ebnf) */
#ifndef MICA_TOKEN_H
#define MICA_TOKEN_H

#include <stddef.h>

/* X(name, text): text is the spelling for keywords and punctuators. */
#define MICA_KEYWORDS(X) \
    X(KW_CLASS, "class")       X(KW_PUBLIC, "public")     X(KW_PRIVATE, "private") \
    X(KW_VOID, "void")         X(KW_BOOL, "bool")         X(KW_FLOAT, "float") \
    X(KW_CHAR, "char")         X(KW_INT, "int")           X(KW_INT8, "int8") \
    X(KW_UINT8, "uint8")       X(KW_INT16, "int16")       X(KW_UINT16, "uint16") \
    X(KW_INT32, "int32")       X(KW_UINT32, "uint32")     X(KW_INT64, "int64") \
    X(KW_UINT64, "uint64")     X(KW_IF, "if")             X(KW_ELSE, "else") \
    X(KW_WHILE, "while")       X(KW_DO, "do")             X(KW_FOR, "for") \
    X(KW_RETURN, "return")     X(KW_BREAK, "break")       X(KW_CONTINUE, "continue") \
    X(KW_NEW, "new")           X(KW_DELETE, "delete")     X(KW_THIS, "this") \
    X(KW_NULL, "null")         X(KW_TRUE, "true")         X(KW_FALSE, "false") \
    X(KW_SIZEOF, "sizeof")     X(KW_CONST, "const")       X(KW_EXTERN, "extern") \
    X(KW_SWITCH, "switch")     X(KW_CASE, "case")         X(KW_DEFAULT, "default") \
    X(KW_VOLATILE, "volatile")

#define MICA_PUNCTUATORS(X) \
    X(P_LBRACE, "{")   X(P_RBRACE, "}")   X(P_LPAREN, "(")  X(P_RPAREN, ")") \
    X(P_LBRACKET, "[") X(P_RBRACKET, "]") X(P_SEMI, ";")    X(P_COMMA, ",") \
    X(P_DOT, ".")      X(P_ELLIPSIS, "...") X(P_QUESTION, "?") X(P_COLON, ":") \
    X(P_TILDE, "~")    X(P_NOT, "!")      X(P_NE, "!=")     X(P_ASSIGN, "=") \
    X(P_EQ, "==")      X(P_PLUS, "+")     X(P_PLUSPLUS, "++") X(P_PLUS_ASSIGN, "+=") \
    X(P_MINUS, "-")    X(P_MINUSMINUS, "--") X(P_MINUS_ASSIGN, "-=") \
    X(P_STAR, "*")     X(P_STAR_ASSIGN, "*=") X(P_SLASH, "/") X(P_SLASH_ASSIGN, "/=") \
    X(P_PERCENT, "%")  X(P_PERCENT_ASSIGN, "%=") \
    X(P_AMP, "&")      X(P_ANDAND, "&&")  X(P_AMP_ASSIGN, "&=") \
    X(P_PIPE, "|")     X(P_OROR, "||")    X(P_PIPE_ASSIGN, "|=") \
    X(P_CARET, "^")    X(P_CARET_ASSIGN, "^=") \
    X(P_LT, "<")       X(P_LE, "<=")      X(P_SHL, "<<")    X(P_SHL_ASSIGN, "<<=") \
    X(P_GT, ">")       X(P_GE, ">=")      X(P_SHR, ">>")    X(P_SHR_ASSIGN, ">>=")

typedef enum TokenKind
{
    TOK_EOF = 0,
    TOK_ERROR,
    TOK_IDENT,
    TOK_INT_LITERAL,
    TOK_FLOAT_LITERAL,
    TOK_CHAR_LITERAL,
    TOK_STRING_LITERAL,
#define X(name, text) TOK_##name,
    MICA_KEYWORDS(X)
    MICA_PUNCTUATORS(X)
#undef X
    TOK_COUNT
} TokenKind;

typedef struct Token
{
    TokenKind   kind;
    const char* start;   /* points into the source buffer (not owned) */
    size_t      length;
    int         line;    /* 1-based */
    int         column;  /* 1-based */
    const char* error;   /* only for TOK_ERROR: static message */
} Token;

/* Printable name of a kind, e.g. "KW_CLASS", "IDENT". */
const char* token_kind_name(TokenKind kind);

/* Spelling of a keyword or punctuator ("class", "<<="), else NULL. */
const char* token_text(TokenKind kind);

/* Returns the keyword kind for text, or TOK_IDENT if it is not a keyword. */
TokenKind token_keyword_kind(const char* text, size_t length);

#endif /* MICA_TOKEN_H */
