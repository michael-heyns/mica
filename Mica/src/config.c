/* config.c - see config.h */
#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void config_defaults(MicaConfig* cfg)
{
    cfg->stack_limit  = 0;
    cfg->global_limit = 0;
    cfg->pointer_size = 4;
    cfg->atomic_size  = 4;
    cfg->float_double = 0;
    cfg->stack_size         = 0;
    cfg->call_overhead      = 8;
    cfg->interrupt_overhead = 32;
    cfg->interrupt_nesting  = 1;
    cfg->extern_stack       = 64;
    cfg->verbose      = 0;
    cfg->stack_report = 0;
}

/* "256", "4K" -> bytes. Returns 1 on success. */
static int parse_size(const char* text, long* out)
{
    char* end = NULL;
    long  v;

    if (text[0] == '\0' || !isdigit((unsigned char)text[0]))
    {
        return 0;
    }
    v = strtol(text, &end, 10);
    if (end == text || v < 0)
    {
        return 0;
    }
    if (*end == 'k' || *end == 'K')
    {
        v *= 1024;
        end++;
    }
    if (*end != '\0')
    {
        return 0;
    }
    *out = v;
    return 1;
}

int config_set(MicaConfig* cfg, const char* key, const char* value, char* err, size_t err_size)
{
    long v = 0;

    if (strcmp(key, "float_type") == 0)
    {
        if (strcmp(value, "float") == 0)       { cfg->float_double = 0; return 1; }
        if (strcmp(value, "double") == 0)      { cfg->float_double = 1; return 1; }
        snprintf(err, err_size, "float_type must be 'float' or 'double', not '%s'", value);
        return 0;
    }

    if (strcmp(key, "stack_object_limit") == 0 || strcmp(key, "global_object_limit") == 0 ||
        strcmp(key, "pointer_size") == 0 || strcmp(key, "atomic_size") == 0 ||
        strcmp(key, "stack_size") == 0 || strcmp(key, "call_overhead") == 0 ||
        strcmp(key, "interrupt_overhead") == 0 || strcmp(key, "interrupt_nesting") == 0 ||
        strcmp(key, "extern_stack") == 0)
    {
        if (!parse_size(value, &v))
        {
            snprintf(err, err_size, "'%s' needs a whole number of bytes (e.g. 256 or 4K), not '%s'", key, value);
            return 0;
        }
    }
    else
    {
        snprintf(err, err_size, "unknown setting '%s' (known: stack_object_limit, global_object_limit, "
                                "pointer_size, atomic_size, stack_size, call_overhead, interrupt_overhead, "
                                "interrupt_nesting, extern_stack, float_type)", key);
        return 0;
    }

    if (strcmp(key, "pointer_size") == 0)
    {
        if (v != 2 && v != 4 && v != 8)
        {
            snprintf(err, err_size, "pointer_size must be 2, 4 or 8, not %ld", v);
            return 0;
        }
        cfg->pointer_size = (int)v;
    }
    else if (strcmp(key, "stack_size") == 0)
    {
        cfg->stack_size = v;
    }
    else if (strcmp(key, "call_overhead") == 0)
    {
        cfg->call_overhead = (int)v;
    }
    else if (strcmp(key, "interrupt_overhead") == 0)
    {
        cfg->interrupt_overhead = (int)v;
    }
    else if (strcmp(key, "extern_stack") == 0)
    {
        cfg->extern_stack = (int)v;
    }
    else if (strcmp(key, "interrupt_nesting") == 0)
    {
        if (v < 1 || v > 16)
        {
            snprintf(err, err_size, "interrupt_nesting must be between 1 and 16, not %ld", v);
            return 0;
        }
        cfg->interrupt_nesting = (int)v;
    }
    else if (strcmp(key, "atomic_size") == 0)
    {
        if (v != 1 && v != 2 && v != 4 && v != 8)
        {
            snprintf(err, err_size, "atomic_size must be 1, 2, 4 or 8, not %ld", v);
            return 0;
        }
        cfg->atomic_size = (int)v;
    }
    else if (strcmp(key, "stack_object_limit") == 0)
    {
        cfg->stack_limit = v;
    }
    else
    {
        cfg->global_limit = v;
    }
    return 1;
}

static char* trim(char* s)
{
    char* end;
    while (*s != '\0' && isspace((unsigned char)*s))
    {
        s++;
    }
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
    {
        end--;
    }
    *end = '\0';
    return s;
}

int config_load_file(MicaConfig* cfg, const char* path)
{
    FILE* f = fopen(path, "rb");
    char  line[512];
    int   lineno = 0;
    int   errors = 0;

    if (f == NULL)
    {
        return 0;
    }
    while (fgets(line, sizeof line, f) != NULL)
    {
        char* text = line;
        char* cut;
        char* eq;
        char  err[256];

        lineno++;
        cut = strstr(text, "//");
        if (cut != NULL) { *cut = '\0'; }
        cut = strchr(text, '#');
        if (cut != NULL) { *cut = '\0'; }
        text = trim(text);
        if (text[0] == '\0')
        {
            continue;
        }
        eq = strchr(text, '=');
        if (eq == NULL)
        {
            fprintf(stderr, "%s(%d,1): error: expected 'setting = value'\n", path, lineno);
            errors++;
            continue;
        }
        *eq = '\0';
        if (!config_set(cfg, trim(text), trim(eq + 1), err, sizeof err))
        {
            fprintf(stderr, "%s(%d,1): error: %s\n", path, lineno, err);
            errors++;
        }
    }
    fclose(f);
    return errors;
}
