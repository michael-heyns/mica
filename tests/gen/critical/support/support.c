static int depth = 0;

int crit_enter(void)
{
    return depth++;
}

void crit_exit(int saved)
{
    depth = saved;
}

int crit_now(void)
{
    return depth;
}
