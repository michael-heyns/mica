/* Forced into every generated .c (cl /FI): declares the stand-in registers. */
#include <stdint.h>
#include "mica_types.h"
extern uint32_t sim_odr;
extern const uint32_t sim_idr;
extern uint32_t sim_timers[4];
extern uint8_t sim_secret;
extern Uart sim_uart;
