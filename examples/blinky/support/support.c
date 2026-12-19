/* A pretend chip for running the example on a PC: the timer interrupt fires each time the
   program "sleeps". */
#include "main.h"
#include "hal.h"

void wait_for_interrupt(void)
{
    SysTick_Handler();
}

uint32_t sim_odr;
