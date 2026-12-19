/* The C side of the showcase: what the extern declarations in board.mica refer to. */
#include <stdint.h>

void fire_pulse(void);                 /* the (pretend) hardware raises the pulse interrupt */
void fire_spare(void);                 /* ... and the spare one */
int sum_args(int count, ...);          /* sums its arguments; Mica declares it as 'sum_args(...)' */
uint32_t slow_hash(const char* text);  /* a small string hash */
