/* parser.h - recursive-descent parser for Mica.

   Two passes over the whole set of input files:
     1. session_scan_classes() on every file - collects all class names, so
        the parser can tell 'MyClass a(5);' and '(MyClass*)p' from ordinary
        expressions (see GRAMMAR.ebnf, Q4).
     2. parse_unit() on every file - builds the syntax tree.

   Errors are printed to stderr as  file(line,col): error: message  and
   counted in Session.error_count. The parser recovers and carries on, so one
   run reports several errors. */
#ifndef MICA_PARSER_H
#define MICA_PARSER_H

#include "arena.h"
#include "ast.h"

typedef struct Session
{
    Arena        arena;          /* owns all AST nodes and strings */
    const char** class_names;
    int          class_count;
    int          class_cap;
    int          error_count;
} Session;

void session_init(Session* s);
void session_free(Session* s);

/* Pass 1. Lexical errors are ignored here; parse_unit reports them. */
void session_scan_classes(Session* s, const char* source, const char* filename);

/* Pass 2. Never returns NULL; check s->error_count afterwards. */
Unit* parse_unit(Session* s, const char* source, const char* filename);

#endif /* MICA_PARSER_H */
