/* Forced into every generated .c (cl /FI) BEFORE mlib.h, to show that M_INTERRUPT can be defined from outside. */
#define M_INTERRUPT(name) __declspec(noinline)
