/* Forced into every generated .c (cl /FI): "interrupts off" is just a counter on the PC. */
int crit_enter(void);
void crit_exit(int saved);
#define M_CRITICAL_ENTER(s) int s = crit_enter()
#define M_CRITICAL_EXIT(s)  crit_exit(s)
