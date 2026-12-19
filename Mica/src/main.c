/* main.c - command line driver for the Mica transpiler. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen.h"
#include "config.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"

#define MICA_VERSION "0.7.1"

typedef enum Mode
{
    MODE_GENERATE,     /* parse, check, write C files (default) */
    MODE_CHECK,        /* parse and check only */
    MODE_TYPED,        /* parse, check, print the tree with types */
    MODE_AST,          /* parse only, print the tree */
    MODE_TOKENS        /* lex only, print the tokens */
} Mode;

static void print_usage(void)
{
    printf("Mica %s - Mica to C transpiler (early development)\n\n", MICA_VERSION);
    printf("Usage:\n");
    printf("  mica [--out <folder>] [--line-directives] <file.mica> [more files...]\n");
    printf("                                  check, then write C files (default folder: out)\n");
    printf("                                  --line-directives: add #line so C compiler messages and\n");
    printf("                                  debugger steps point at the .mica source\n");
    printf("  mica --check       <files...>   parse and check only\n");
    printf("  --stack-report                  (with --check or the default mode) print the estimated stack use;\n");
    printf("                                  set stack_size in mica.cfg to have it checked as a budget\n");
    printf("  mica --dump-typed  <files...>   parse and check, print the tree with types\n");
    printf("  mica --dump-ast    <files...>   parse only, print the tree\n");
    printf("  mica --dump-tokens <files...>   print the tokens\n");
    printf("\nAll files given belong to one program and share one namespace.\n");
    printf("\nConfiguration (C functions in *.externs, settings in mica.cfg) is loaded automatically from:\n");
    printf("  1. the folder named by the MICA_CONFIG environment variable, if set; otherwise the\n");
    printf("     'config' folder next to mica.exe (or in a parent folder of it)\n");
    printf("  2. the folder of each source file and the current folder (these add to or override 1.)\n");
    printf("  3. --set <setting>=<value>   (overrides everything)\n");
    printf("--no-externs turns off the loading of *.externs; --verbose lists the files used.\n");
    printf("Settings: stack_object_limit, global_object_limit, pointer_size, atomic_size, stack_size,\n");
    printf("call_overhead, interrupt_overhead, interrupt_nesting, extern_stack, float_type (see config\\mica.cfg).\n");
}

/* ======================================================================
   Small string list and path helpers
   ====================================================================== */

typedef struct StrList
{
    char** items;
    int    count;
    int    cap;
} StrList;

static char* dup_string(const char* s)
{
    size_t n = strlen(s) + 1;
    char*  r = (char*)malloc(n);
    if (r == NULL)
    {
        fprintf(stderr, "mica: fatal: out of memory\n");
        exit(3);
    }
    memcpy(r, s, n);
    return r;
}

static void list_add(StrList* l, const char* s)
{
    if (l->count == l->cap)
    {
        int    nc = l->cap == 0 ? 16 : l->cap * 2;
        char** ni = (char**)realloc(l->items, (size_t)nc * sizeof(char*));
        if (ni == NULL)
        {
            fprintf(stderr, "mica: fatal: out of memory\n");
            exit(3);
        }
        l->items = ni;
        l->cap   = nc;
    }
    l->items[l->count++] = dup_string(s);
}

static void list_free(StrList* l)
{
    int i;
    for (i = 0; i < l->count; i++)
    {
        free(l->items[i]);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap   = 0;
}

static int compare_strings(const void* a, const void* b)
{
    return strcmp(*(char* const*)a, *(char* const*)b);
}

/* absolute path with forward slashes (heap string) */
static char* absolute_path(const char* path)
{
    char* r;
    char* p;
#ifdef _WIN32
    r = _fullpath(NULL, path, 0);
    if (r == NULL)
    {
        r = dup_string(path);
    }
#else
    r = dup_string(path);
#endif
    for (p = r; *p != '\0'; p++)
    {
        if (*p == '\\')
        {
            *p = '/';
        }
    }
    return r;
}

static int same_path(const char* a, const char* b)
{
    char* x = absolute_path(a);
    char* y = absolute_path(b);
#ifdef _WIN32
    int   same = _stricmp(x, y) == 0;
#else
    int   same = strcmp(x, y) == 0;
#endif
    free(x);
    free(y);
    return same;
}

/* "a/b/c.mica" -> "a/b" ; "c.mica" -> "." */
static char* directory_of(const char* path)
{
    const char* last = NULL;
    const char* p;
    char*       r;

    for (p = path; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            last = p;
        }
    }
    if (last == NULL)
    {
        return dup_string(".");
    }
    r = (char*)malloc((size_t)(last - path) + 2);
    if (r == NULL)
    {
        exit(3);
    }
    memcpy(r, path, (size_t)(last - path));
    r[last - path] = '\0';
    if (r[0] == '\0')
    {
        r[0] = '/';
        r[1] = '\0';
    }
    return r;
}

static int is_directory(const char* path)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static int ends_with(const char* s, const char* suffix)
{
    size_t ls = strlen(s);
    size_t lx = strlen(suffix);
    return ls >= lx && strcmp(s + ls - lx, suffix) == 0;
}

/* Appends "<dir>/<name>" for every *.externs file in dir, sorted by name. */
static void list_externs(const char* dir, StrList* out)
{
    StrList names = { NULL, 0, 0 };
    int     i;

#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    char             pattern[1024];
    HANDLE           h;

    snprintf(pattern, sizeof pattern, "%s/*.externs", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && ends_with(fd.cFileName, ".externs"))
            {
                list_add(&names, fd.cFileName);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR* d = opendir(dir);
    if (d != NULL)
    {
        struct dirent* e;
        while ((e = readdir(d)) != NULL)
        {
            if (ends_with(e->d_name, ".externs"))
            {
                list_add(&names, e->d_name);
            }
        }
        closedir(d);
    }
#endif
    if (names.count > 1)
    {
        qsort(names.items, (size_t)names.count, sizeof(char*), compare_strings);
    }
    for (i = 0; i < names.count; i++)
    {
        char full[1536];
        snprintf(full, sizeof full, "%s/%s", dir, names.items[i]);
        list_add(out, full);
    }
    list_free(&names);
}

/* Folder that holds the compiler's own executable. */
static char* executable_dir(const char* argv0)
{
#ifdef _WIN32
    char buf[1024];
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)sizeof buf);
    if (n > 0 && n < sizeof buf)
    {
        return directory_of(buf);
    }
#endif
    return directory_of(argv0);
}

static int file_exists(const char* path)
{
    FILE* f = fopen(path, "rb");
    if (f == NULL)
    {
        return 0;
    }
    fclose(f);
    return 1;
}

/* The home configuration folder (default *.externs and mica.cfg): the folder named by
   the MICA_CONFIG environment variable, else a 'config' folder next to the executable
   or in one of its parent folders (so the development tree bin\x64\Debug\mica.exe
   finds <repo>\config). NULL if there is none. */
static char* find_home_config(const char* argv0)
{
    const char* env = getenv("MICA_CONFIG");
    char*       dir;
    int         level;

    if (env != NULL && env[0] != '\0')
    {
        if (is_directory(env))
        {
            return dup_string(env);
        }
        fprintf(stderr, "mica: warning: MICA_CONFIG is set to '%s', but that folder does not exist\n", env);
    }

    {
        char* exe_dir = executable_dir(argv0);
        dir = absolute_path(exe_dir);
        free(exe_dir);
    }
    for (level = 0; level < 6; level++)
    {
        char    cand[1100];
        char    cfgfile[1200];
        StrList probe = { NULL, 0, 0 };
        char*   parent;

        snprintf(cand, sizeof cand, "%s/config", dir);
        if (is_directory(cand))
        {
            list_externs(cand, &probe);
            snprintf(cfgfile, sizeof cfgfile, "%s/mica.cfg", cand);
            if (probe.count > 0 || file_exists(cfgfile))
            {
                list_free(&probe);
                free(dir);
                return dup_string(cand);
            }
            list_free(&probe);
        }
        parent = directory_of(dir);
        if (strcmp(parent, dir) == 0 || strcmp(parent, ".") == 0)
        {
            free(parent);
            break;
        }
        free(dir);
        dir = parent;
    }
    free(dir);
    return NULL;
}

/* ======================================================================
   Reading files, token dump
   ====================================================================== */

/* Reads a whole file into a NUL-terminated heap buffer, or returns NULL. */
static char* read_file(const char* path)
{
    FILE*  f = fopen(path, "rb");
    long   size;
    char*  buf;
    size_t got;

    if (f == NULL)
    {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return NULL;
    }
    buf = (char*)malloc((size_t)size + 1);
    if (buf == NULL)
    {
        fclose(f);
        return NULL;
    }
    got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

/* Returns the number of lexical errors found. */
static int dump_tokens(const char* path)
{
    char*  source = read_file(path);
    Lexer  lx;
    Token  t;
    int    errors = 0;

    if (source == NULL)
    {
        fprintf(stderr, "%s: error: cannot read file\n", path);
        return 1;
    }

    lexer_init(&lx, source, path);
    do
    {
        t = lexer_next(&lx);
        if (t.kind == TOK_ERROR)
        {
            /* same layout Visual Studio uses, so errors are clickable */
            fprintf(stderr, "%s(%d,%d): error: %s: '%.*s'\n", path, t.line, t.column,
                    t.error, (int)t.length, t.start);
            errors++;
        }
        else
        {
            printf("%4d:%-3d %-16s %.*s\n", t.line, t.column, token_kind_name(t.kind),
                   (int)t.length, t.start);
        }
    } while (t.kind != TOK_EOF);

    free(source);
    return errors;
}

/* ======================================================================
   Compiling
   ====================================================================== */

/* Runs the compiler stages on all files together (they share one namespace).
   The first 'nhidden' files are auto-loaded externs: they are not printed in tree dumps.
   Returns the number of errors. */
static int compile_files(int count, char** paths, int nhidden, Mode mode, const char* outdir,
                         int line_directives, const MicaConfig* cfg)
{
    Session session;
    char**  sources = (char**)calloc((size_t)count, sizeof(char*));
    Unit**  units   = (Unit**)calloc((size_t)count, sizeof(Unit*));
    int     i;
    int     read_errors = 0;
    int     errors;

    if (sources == NULL || units == NULL)
    {
        free(sources);
        free(units);
        return 1;
    }
    session_init(&session);

    for (i = 0; i < count; i++)
    {
        sources[i] = read_file(paths[i]);
        if (sources[i] == NULL)
        {
            fprintf(stderr, "%s: error: cannot read file\n", paths[i]);
            read_errors++;
        }
    }

    /* pass 1: class names from every file */
    for (i = 0; i < count; i++)
    {
        if (sources[i] != NULL)
        {
            session_scan_classes(&session, sources[i], paths[i]);
        }
    }

    /* pass 2: parse */
    for (i = 0; i < count; i++)
    {
        if (sources[i] != NULL)
        {
            units[i] = parse_unit(&session, sources[i], paths[i]);
        }
    }

    /* pass 3: semantic checks, only if the files parsed cleanly */
    if (mode != MODE_AST && session.error_count == 0 && read_errors == 0)
    {
        sema_check(&session, units, count, cfg);
    }

    /* stack usage estimate: printed with --stack-report, and checked against stack_size if that is set */
    if ((mode == MODE_GENERATE || mode == MODE_CHECK) && session.error_count == 0 && read_errors == 0)
    {
        stack_analyze(&session, units, count, cfg);
    }

    if (session.error_count == 0 && read_errors == 0)
    {
        if (mode == MODE_AST || mode == MODE_TYPED)
        {
            for (i = nhidden; i < count; i++)
            {
                ast_dump_unit(stdout, units[i], mode == MODE_TYPED);
            }
        }
        else if (mode == MODE_GENERATE)
        {
            codegen_generate(&session, units, count, outdir, line_directives, cfg);
        }
    }

    errors = session.error_count + read_errors;
    if (errors > 0)
    {
        fprintf(stderr, "%d error%s\n", errors, errors == 1 ? "" : "s");
    }

    for (i = 0; i < count; i++)
    {
        free(sources[i]);
    }
    free(sources);
    free(units);
    session_free(&session);
    return errors;
}

int main(int argc, char* argv[])
{
    Mode        mode   = MODE_GENERATE;
    const char* outdir = "out";
    int         line_directives = 0;
    int         use_externs = 1;
    int         verbose = 0;
    StrList     user = { NULL, 0, 0 };
    StrList     all  = { NULL, 0, 0 };
    StrList     sets = { NULL, 0, 0 };
    MicaConfig  cfg;
    int         nauto = 0;
    int         i, j;
    int         errors = 0;

    config_defaults(&cfg);

    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--check") == 0)             { mode = MODE_CHECK; }
        else if (strcmp(argv[i], "--dump-typed") == 0)   { mode = MODE_TYPED; }
        else if (strcmp(argv[i], "--dump-ast") == 0)     { mode = MODE_AST; }
        else if (strcmp(argv[i], "--dump-tokens") == 0)  { mode = MODE_TOKENS; }
        else if (strcmp(argv[i], "--line-directives") == 0) { line_directives = 1; }
        else if (strcmp(argv[i], "--no-externs") == 0)   { use_externs = 0; }
        else if (strcmp(argv[i], "--verbose") == 0)      { verbose = 1; }
        else if (strcmp(argv[i], "--stack-report") == 0) { cfg.stack_report = 1; }
        else if (strcmp(argv[i], "--set") == 0)
        {
            if (i + 1 >= argc || strchr(argv[i + 1], '=') == NULL)
            {
                fprintf(stderr, "mica: --set needs <setting>=<value>\n");
                return 2;
            }
            list_add(&sets, argv[++i]);
        }
        else if (strcmp(argv[i], "--out") == 0)
        {
            if (i + 1 >= argc)
            {
                fprintf(stderr, "mica: --out needs a folder name\n");
                return 2;
            }
            outdir = argv[++i];
        }
        else if (strncmp(argv[i], "--", 2) == 0)
        {
            fprintf(stderr, "mica: unknown option '%s'\n\n", argv[i]);
            print_usage();
            return 2;
        }
        else
        {
            list_add(&user, argv[i]);
        }
    }

    if (user.count == 0)
    {
        print_usage();
        list_free(&user);
        return argc < 2 ? 0 : 2;
    }

    if (mode == MODE_TOKENS)
    {
        for (i = 0; i < user.count; i++)
        {
            errors += dump_tokens(user.items[i]);
        }
        list_free(&user);
        return errors == 0 ? 0 : 1;
    }

    /* Auto-loaded extern declarations come first, so that the project's own
       declarations (loaded later) override the defaults. */
    cfg.verbose = verbose;
    if (mode != MODE_AST)
    {
        StrList found = { NULL, 0, 0 };
        StrList dirs  = { NULL, 0, 0 };
        char*   home  = find_home_config(argv[0]);

        if (home != NULL)
        {
            char cfgfile[1200];
            if (use_externs)
            {
                list_externs(home, &found);
            }
            snprintf(cfgfile, sizeof cfgfile, "%s/mica.cfg", home);
            if (file_exists(cfgfile))
            {
                if (verbose)
                {
                    printf("config: %s\n", cfgfile);
                }
                errors += config_load_file(&cfg, cfgfile);
            }
        }
        else if (use_externs)
        {
            fprintf(stderr, "mica: warning: no 'config' folder with *.externs found next to mica.exe "
                            "(set MICA_CONFIG), so C functions such as printf are unknown\n");
        }
        for (i = 0; i < user.count; i++)
        {
            char* d = directory_of(user.items[i]);
            int   seen = 0;
            for (j = 0; j < dirs.count; j++)
            {
                if (same_path(dirs.items[j], d)) { seen = 1; }
            }
            if (!seen && !(home != NULL && same_path(home, d)))
            {
                list_add(&dirs, d);
            }
            free(d);
        }
        {
            int seen = 0;
            for (j = 0; j < dirs.count; j++)
            {
                if (same_path(dirs.items[j], ".")) { seen = 1; }
            }
            if (!seen && !(home != NULL && same_path(home, ".")))
            {
                list_add(&dirs, ".");
            }
        }
        for (i = 0; i < dirs.count; i++)
        {
            char cfgfile[1200];
            if (use_externs)
            {
                list_externs(dirs.items[i], &found);
            }
            snprintf(cfgfile, sizeof cfgfile, "%s/mica.cfg", dirs.items[i]);
            if (file_exists(cfgfile))
            {
                if (verbose)
                {
                    printf("config: %s\n", cfgfile);
                }
                errors += config_load_file(&cfg, cfgfile);
            }
        }

        for (i = 0; i < found.count; i++)
        {
            int dup = 0;
            for (j = 0; j < all.count; j++)
            {
                if (same_path(all.items[j], found.items[i])) { dup = 1; }
            }
            if (!dup)
            {
                list_add(&all, found.items[i]);
                if (verbose)
                {
                    printf("externs: %s\n", found.items[i]);
                }
            }
        }
        nauto = all.count;
        list_free(&found);
        list_free(&dirs);
        free(home);
    }

    for (i = 0; i < user.count; i++)
    {
        int dup = 0;
        for (j = 0; j < all.count; j++)
        {
            if (same_path(all.items[j], user.items[i])) { dup = 1; }
        }
        if (!dup)
        {
            list_add(&all, user.items[i]);
        }
    }

    for (i = 0; i < sets.count; i++)
    {
        char  err[256];
        char* eq = strchr(sets.items[i], '=');
        *eq = '\0';
        if (!config_set(&cfg, sets.items[i], eq + 1, err, sizeof err))
        {
            fprintf(stderr, "mica: error: --set: %s\n", err);
            errors++;
        }
    }

    if (errors == 0)
    {
        errors = compile_files(all.count, all.items, nauto, mode, outdir, line_directives, &cfg);
    }
    else
    {
        fprintf(stderr, "%d error%s\n", errors, errors == 1 ? "" : "s");
    }
    list_free(&all);
    list_free(&user);
    list_free(&sets);
    return errors == 0 ? 0 : 1;
}
