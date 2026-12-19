/* config.h - settings from mica.cfg files and --set.

   File format: one  key = value  per line; '#' or '//' start a comment.
   Sizes are in bytes and may end in K (kilobytes): 4K = 4096.

     stack_object_limit   Local objects of a class bigger than this many bytes, and local
                          arrays bigger than this, are allocated from the heap instead of
                          living on the stack (0 = never; the default). const arrays stay.
     global_object_limit  The same for global objects and arrays: bigger ones are allocated
                          at program start instead of using static memory (0 = never).
     pointer_size         Size of a pointer on the target, used to estimate class
                          sizes (default 4).
     atomic_size          How many bytes the processor reads or writes in one
                          uninterruptible step (1, 2, 4 or 8; default 4). A variable that
                          an interrupt handler modifies and that is wider than this must be
                          accessed inside a 'critical' block.

     float_type           'float' (default) or 'double': the C type that Mica's 'float'
                          becomes. Use double on a PC or a chip with a double-precision FPU;
                          float on small chips, where a double is 8 bytes and slow.

   Stack analysis (an estimate: Mica cannot see what the C compiler really does):
     stack_size           Stack budget in bytes (default 0 = no check). If the estimated worst
                          case (main + the deepest interrupt handlers) is bigger, it is an error.
     call_overhead        Bytes per call: return address and saved registers (default 8).
     interrupt_overhead   Bytes pushed when an interrupt starts (default 32: ARM Cortex-M).
     interrupt_nesting    Handlers that can be active at once (default 1).
     extern_stack         Bytes assumed for a call into an extern C function (default 64);
                          one function can say  stack N  in its extern declaration.

   Files are read in this order, later values override earlier ones:
     the home config folder, then the project folders, then --set key=value. */
#ifndef MICA_CONFIG_H
#define MICA_CONFIG_H

#include <stddef.h>

typedef struct MicaConfig
{
    long stack_limit;
    long global_limit;
    int  pointer_size;
    int  atomic_size;
    int  float_double;         /* 1: Mica's 'float' is C 'double' (float_type = double) */
    long stack_size;           /* stack budget in bytes for the whole program (0 = do not check) */
    int  call_overhead;        /* bytes every call costs: return address + saved registers */
    int  interrupt_overhead;   /* bytes the hardware/entry code pushes when a handler starts */
    int  interrupt_nesting;    /* how many handlers can be active at the same time */
    int  extern_stack;         /* bytes assumed for a call into an extern C function */
    int  verbose;          /* not a file setting: set by --verbose */
    int  stack_report;     /* not a file setting: set by --stack-report */
} MicaConfig;

void config_defaults(MicaConfig* cfg);

/* Applies one setting. Returns 1 on success; otherwise 0 and a message in err. */
int config_set(MicaConfig* cfg, const char* key, const char* value, char* err, size_t err_size);

/* Reads a mica.cfg file. Problems are printed as  file(line,1): error: message .
   Returns the number of errors (0 also if the file does not exist). */
int config_load_file(MicaConfig* cfg, const char* path);

#endif /* MICA_CONFIG_H */
