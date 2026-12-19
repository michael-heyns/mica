/* A pretend chip and C library for running the showcase on a PC. */
#include <stdarg.h>
#include <stdint.h>

#include "Gpio.h"
#include "board.h"
#include "showcase.h"

uint32_t sim_ticks;
const uint32_t sim_status = 5;
uint16_t sim_leds[2];
Gpio sim_gpio;
uint8_t sim_priv;

void fire_pulse(void)
{
    Pulse_Handler();
}

void fire_spare(void)
{
    Spare_Handler();
}

int sum_args(int count, ...)
{
    va_list args;
    int total = 0;
    int i;

    va_start(args, count);
    for (i = 0; i < count; i++)
    {
        total += va_arg(args, int);
    }
    va_end(args);
    return total;
}

uint32_t slow_hash(const char* text)
{
    uint32_t hash = 5381;                       /* djb2 */
    while (*text != '\0')
    {
        hash = hash * 33 + (unsigned char)*text;
        text++;
    }
    return hash;
}
