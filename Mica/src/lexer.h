/* lexer.h - turns Mica source text into tokens */
#ifndef MICA_LEXER_H
#define MICA_LEXER_H

#include "token.h"

typedef struct Lexer
{
    const char* source;     /* NUL-terminated, not owned */
    const char* cursor;
    const char* filename;   /* for messages, not owned */
    int         line;
    int         column;
} Lexer;

void  lexer_init(Lexer* lx, const char* source, const char* filename);

/* Returns the next token. At end of input it returns TOK_EOF forever.
   Lexical problems are returned as TOK_ERROR tokens (with ->error set);
   lexing continues after them so several errors can be reported. */
Token lexer_next(Lexer* lx);

#endif /* MICA_LEXER_H */
