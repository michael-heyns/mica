/* Forced into every generated .c (cl /FI): on the PC the register is a plain variable and
   there are no interrupts to switch off. */
#include <stdint.h>
extern uint32_t sim_odr;
#define GPIOA_ODR sim_odr
#define M_CRITICAL_ENTER(s) ((void)0)
#define M_CRITICAL_EXIT(s)  ((void)0)
