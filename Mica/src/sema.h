/* sema.h - semantic checks for Mica.

   Runs after parsing, over all units together. It
     - builds the symbol tables (classes, globals, members),
     - checks names, access (private/public), types, casts, constructors,
       return paths, and a set of common-bug rules (see DESIGN.md),
     - annotates the tree (Expr.sem_type, resolved symbols, ...) for the
       C generator.
   Errors are printed as  file(line,col): error: message  and counted in
   Session.error_count. Returns the number of errors found by this pass. */
#ifndef MICA_SEMA_H
#define MICA_SEMA_H

#include "config.h"
#include "parser.h"

/* cfg may be NULL (defaults). It supplies pointer_size and atomic_size. */
int sema_check(Session* session, Unit** units, int unit_count, const MicaConfig* cfg);

/* Control never reaches the end of this statement (it returns, breaks or continues).
   Used by the C generator to avoid emitting unreachable code. */
int sema_terminates(const Stmt* s);

#endif /* MICA_SEMA_H */
