/* Forced into every generated .c (cl /FI): on a PC the registers are ordinary variables and there
   are no interrupts to switch off. board.mica wraps each register macro in #ifndef, so these win. */
#include <stdint.h>
#include "mica_types.h"

extern uint32_t sim_ticks;
extern const uint32_t sim_status;
extern uint16_t sim_leds[2];
extern Gpio sim_gpio;
extern uint8_t sim_priv;

#define TICKS_REG sim_ticks
#define STATUS    sim_status
#define LEDS      sim_leds
#define GPIOA     sim_gpio
#define PRIV      sim_priv

#define M_CRITICAL_ENTER(s) ((void)0)
#define M_CRITICAL_EXIT(s)  ((void)0)
