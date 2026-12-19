/* codegen.h - generates readable C from a checked Mica program.

   Output (written into out_dir):
     <Class>.h / <Class>.c    one pair per class
     <source>.h / <source>.c  functions and globals of each .mica file (the .h
                              only if something is public); extern-only files
                              (e.g. std.externs) produce nothing
     mica_types.h             forward typedefs of all classes
     mlib.h                   common includes and M_ALLOC/M_FREE (only if it
                              does not exist yet, so you can edit it)
   Files whose content did not change are not rewritten.

   With line_directives set, "#line N "file.mica"" is written before each
   statement and function, so C compiler messages and debugger steps refer
   to the Mica source instead of the generated C.

   Needs a program that passed sema_check() without errors. Returns the number
   of errors (unsupported constructs, file problems). */
#ifndef MICA_CODEGEN_H
#define MICA_CODEGEN_H

#include "config.h"
#include "parser.h"

/* cfg may be NULL (defaults: no size limits). */
int codegen_generate(Session* session, Unit** units, int unit_count, const char* out_dir,
                     int line_directives, const MicaConfig* cfg);

/* Estimates the worst-case stack use (main + interrupt handlers) from the call graph and the
   sizes of parameters and locals. With cfg->stack_report it prints the analysis; with
   cfg->stack_size > 0 it reports an error if the estimate is over the budget, or if recursion
   makes it impossible to bound. Needs a program that passed sema_check(). Returns the number
   of errors. */
int stack_analyze(Session* session, Unit** units, int unit_count, const MicaConfig* cfg);

#endif /* MICA_CODEGEN_H */
