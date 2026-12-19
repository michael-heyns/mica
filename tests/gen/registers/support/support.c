/* Stand-ins for the hardware registers, used instead of the real addresses on a PC. */
#include "Uart.h"

uint32_t sim_odr;
const uint32_t sim_idr = 0xA5;
uint32_t sim_timers[4];
Uart sim_uart = { 1, 0 };            /* status = 1: ready to send */
uint8_t sim_secret;
