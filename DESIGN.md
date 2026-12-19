# Project Mica - Design Decisions

Code name: **Mica** (compiler `mica.exe`, source extension `.mica`; all tentative).
Chosen because the user dislikes the name "M" (which also clashes with MUMPS and
Power Query M). The folder is still called `M`.

## Added 2026-12-18 (draft 2 decisions)
- Types added: `bool` (`true`/`false`) and `float`. `float` size is a config
  option (default C `float`, may map to `double`). `bool` maps to `<stdbool.h>`
  `bool` or `uint8` via config. `const` allowed in types; `void*` allowed.
- Literals: decimal `1234`, hex `0xABC`, binary `0b0101`, floats `1.5`, `2e3`.
- No field initialisers in v0; fields are set in constructors.
- A `private` class is visible only within its own file.
- **Casts are restricted** (the transpiler should catch other people's cast
  errors): widening numeric conversions are implicit; narrowing or
  sign-changing conversions are an error unless an explicit cast is written;
  pointer casts are an error except to/from `void*`; casting away `const`
  is an error. Details to be finalised in the semantic-check phase.
- **Configuration files** (instead of `using`/`#include`):
  - Search order: the compiler's own home folder (`<exe folder>\config\`)
    first, then the project folder, which adds to or overrides the defaults.
  - `*.externs`: C-callable functions, written as `extern "stdio.h"
    int printf(const char* fmt, ...);`. The header named is `#include`d in the
    generated C only when a function from it is used.
  - `mica.cfg` (`key = value`): common headers to include, runtime header name
    (`mlib.h`), `M_ALLOC`/`M_FREE`, `float` and `bool` mapping, C standard,
    output folder.
  - A starter set for stdio/stdlib/string/math will be supplied in the home
    folder.

## Goal
A pre-compiler (transpiler), written in C and built with Visual Studio, that
translates language "M" into plain, human-readable C. The generated C is then
compiled by GCC or Visual Studio (C). Target: embedded projects and small PC apps.

Think of M as "C with classes", with C#-like syntax (a watered-down core of C#).

## Language scope (v0)
- C#-style classes; constructors `MyClass()`, destructors `~MyClass()`.
- No `using`, no compiler directives, no namespaces.
- All files given to the compiler share one namespace.
- **Everything is public unless marked `private`** (decided 2026-12-19; replaces the earlier
  "everything private" rule). `private` on a class member = usable only inside that class; `private` on a
  class, global function or global variable = usable only inside its own source file. There is no `public` keyword (removed
  2026-12-19: it never changed anything). It stays reserved, and writing it gives the error
  "there is no 'public' in Mica: everything is public unless you write 'private'". `extern` C functions are visible everywhere.
- Entry point: `int main(int argc, char* argv[])`.
- No operator overloading.
- The instance reference is silently passed as the first parameter (`self`).
- Types: `char`, `int`, `int8`, `uint8`, `int16`, `uint16`, `int32`, `uint32`,
  `int64`, `uint64`. `char` == `uint8`, `int` == `int32`.
- No inheritance / virtual methods yet (possible later; needs vtables).
- Fixed-size arrays only; no dynamic arrays; no GC; no reference counting.

## Output rules
- Generated C must look like hand-written, readable C.
- No 1:1 requirement between M files and C/H files (one M file may produce
  many C/H files, or the reverse).
- Naming: `Class_Method`, struct `Class_T` typedef'd to `Class`,
  `Class_Construct`, `Class_Destruct`.
- Headers use include guards; `mlib.h` supplies common includes and macros.
- `main` is emitted into the file of the M source that defines it
  (e.g. `MyProgram.c`), not into a class file.

## Memory model (LOCKED 2026-12-18)
1. **Objects are values.** `MyClass a(5);` declares the object in place
   (stack for locals, static for globals). Generated C:
   `MyClass a; MyClass_Construct(&a, 5);`.
   A class instance used as a field is embedded by value; the parent's
   constructor calls the child's, destructors run in reverse order.
2. **Heap is explicit and opt-in.** `MyClass* p = new MyClass(5);` and
   `delete p;`. `new` expands to `M_ALLOC(sizeof(MyClass))` followed by the
   constructor; a null result is returned to the user to check.
   `M_ALLOC` / `M_FREE` are macros in `mlib.h` so embedded projects can
   substitute their own allocator.
3. **Destructors run automatically at scope exit.** The compiler inserts
   `Destruct` calls at the closing brace and before every `return`, `break`
   and `continue` that leaves the object's scope. Heap objects are only
   destroyed by `delete`.
4. **`.` everywhere, no `->`.** The compiler knows each variable's type and
   emits `.`/`&x` or `->`/`p` as appropriate.
5. **Not in v0:** GC, refcounting, inheritance, virtual methods, dynamic arrays.

### Reference example
M:
```
int main(int argc, char* argv[])
{
    MyClass myclass();
    int v = myclass.GetValue();
    printf("Value v = %d\n", v);
}
```
C:
```c
int main(int argc, char* argv[])
{
    MyClass myclass;
    MyClass_Construct(&myclass);
    int v = MyClass_GetValue(&myclass);
    printf("Value v = %d\n", v);
    MyClass_Destruct(&myclass);
    return 0;
}
```

## C generator (`Mica\src\codegen.c`, added 2026-12-19)
Output files (only changed files are rewritten):
- `<Class>.h/.c` per class; `<source>.h/.c` for the free functions and globals of each `.mica` file
  (`.h` only if something public/non-`main` exists; extern-only files such as std.externs produce nothing;
  if the source name equals a class name the unit becomes `<name>_unit`).
- `mica_types.h` (forward typedefs of all classes), `mlib.h` (stdint/stdbool/stdlib, `M_ALLOC`/`M_FREE`,
  a compile-time check that `char` is unsigned) - written only if missing, so you may edit it.
- Every file starts with a "Generated by Mica ... do not edit" banner.

Naming: `struct Foo_T` + `typedef Foo`; `Foo_Construct` (overloaded constructors get the parameter types:
`Foo_Construct_int_charP`); `Foo_Destruct`; method `Foo_Bar(Foo* self, ...)`; `new Foo(a)` -> `Foo_New(a)`
(M_ALLOC + construct); `delete p` -> `Foo_Delete(p)`; `.` becomes `.` or `->` from the type; unqualified member
use becomes `self->x`. `private` functions/methods/constructors become `static` in the .c and are left out of
the .h. Types: `int`=`int32_t`, `char`=`char` (needs `-funsigned-char` / `/J`), `float`=`float`, `bool`=`bool`.

Objects: locals are constructed in place; destructors are emitted at the end of the scope and before every
`return` (value saved in `mica_ret` first, unless it is a literal), `break` and `continue` that leaves the
object's scope. Embedded objects are constructed first and destroyed last/in reverse order. `{ }` is always
written for `if`/loop bodies. Switch sections that declare variables get their own `{ }`.

Warning-free C: parameters the body does not use get `(void)x;`; Mica's implicit int->float conversion is
written as `(float)x`; `x += y` on 8/16-bit integers becomes `x = (uint8_t)(x + y)` (when `x` has no side
effects); `&&`, `||`, `&`, `|`, `^`, `<<`, `>>` operands that are themselves binary get parentheses.
Names that clash with C (`long`, `static`, `self`, `mica_*` ...) are rejected by the checker.

`--line-directives` (off by default, to keep the C easy to read): writes `#line N "<absolute path>/file.mica"`
before every statement, function and global, so C compiler warnings/errors and debugger steps refer to the
Mica source (e.g. `demo.mica(4): warning C4189: 'forgotten': local variable ...`; clickable in Visual Studio).
Generated boilerplate (`Foo_New`, `Foo_Delete`, implicit constructors) maps to the class line. Test option files:
`tests\gen\<test>\flags.txt` holds extra command-line options for that test.

Not supported yet (reported as errors): objects/arrays declared in a `for` initialiser. Not done: a config to
map `float` to `double`. Tested with Visual Studio's C compiler (`/W4 /WX /J /std:c17`); GCC/Clang are not
installed here, so `-Wall -Wextra` on GCC has not been tried.

## Big objects and global objects (v0.3.0, 2026-12-19)
Settings in `mica.cfg` (see below): `stack_object_limit`, `global_object_limit` (bytes, `4K` = 4096, 0 = off,
the default) and `pointer_size` (2/4/8, default 4).
- **Size estimate.** Mica estimates each class size itself (natural alignment up to 8, pointers = `pointer_size`,
  embedded objects and arrays included; an empty class is 1 byte). `mica --verbose` prints the estimates.
- **Local objects** of a class bigger than `stack_object_limit` are heap-allocated: `Foo* a =
  (Foo*)M_ALLOC_CHECKED(sizeof(Foo)); Foo_Construct(a, ...);` and `Foo_Delete(a);` at scope end and before
  every `return`/`break`/`continue` that leaves the scope (same cleanup machinery as destructors). Mica code is
  unchanged (`a.x`, `&a`); the C uses `a->x` and `a`. A class that embeds a big object is big itself.
- **Big arrays** follow the same two limits (bytes = element size x count): a local array over
  `stack_object_limit` becomes `T* a = (T*)M_ALLOC_CHECKED(sizeof(T) * N);` (zeroed with `memset` when its
  initialiser list is shorter than the array) and `M_FREE(a);` at scope end / before `return`/`break`/`continue`;
  a global array over `global_object_limit` is a pointer allocated in `<unit>_InitGlobals` and freed in
  `DoneGlobals`. Uses stay the same (`a[i]`, passing `a`); `sizeof(a)` is rewritten to `(sizeof(T) * N)` so it
  still means the whole array. **`const` arrays are never moved** (constant tables stay in read-only memory) and
  arrays inside a class count towards the class size. Arrays of pointers use `pointer_size`.
- **Heap exhausted:** `M_ALLOC_FAILED(size)` in `mlib.h` (default `abort()`; must not return; edit it to halt/
  reset/log). An explicit `new` still returns NULL.
- **Safety net:** for every class judged small that is used as a local/global object, the generated .c has
  `M_STATIC_ASSERT(sizeof(Foo) <= limit, ...)`, so a wrong estimate (e.g. wrong `pointer_size`) stops the C build
  instead of overflowing the stack. Classes judged big need no check.
- **Global objects** (`Foo g(args);` at file level) are supported: small ones are static memory, ones bigger than
  `global_object_limit` are a pointer allocated at start (`Foo* g = NULL;`, uses `g->x` / `g`). Each source unit
  with global objects gets `<unit>_InitGlobals()` (constructs in declaration order) and, if needed,
  `<unit>_DoneGlobals()` (reverse order), both declared in its header. `main` calls the InitGlobals of all units
  (command-line file order) first and the DoneGlobals (reverse) on every way out. A library without `main` must
  call them itself. Global objects must not depend on each other's construction (order = file order).
- `mlib.h` carries `#define MICA_MLIB_VERSION 5`. If an older `mlib.h` is found it is left alone and the new
  template is written to `mlib.h.new` with a warning (you may have edited it). `M_ALLOC`/`M_FREE` are only
  defined if not already defined, so a build can replace them: `-DM_ALLOC=my_alloc -DM_FREE=my_free`.
- **Leak checking in tests:** a test folder with a `support\` subfolder (a counting allocator: `test_alloc`,
  `test_free`, `test_live`) is built with `/FItest_support.h /DM_ALLOC=test_alloc /DM_FREE=test_free`, and the
  program prints "live heap blocks at exit: N" (expected 0). Used by `bigobj` and `bigarray`.

## Hardware registers (v0.4.0, 2026-12-19)
- **`volatile`** is a type qualifier like `const` (either order, belongs to the base type: `volatile uint32*` =
  pointer to a volatile uint32). It is written through to the C. Dropping it (implicit conversion or cast) is an
  error: the C compiler could then cache register accesses.
- **Placement:** `volatile uint32 GPIOA_ODR at 0x40020014;`, `const volatile uint32 GPIOA_IDR at 0x40020010;`
  (read-only), `volatile uint32 TIMERS[4] at 0x40000000;`, and a peripheral block as an object:
  `Uart UART1 at 0x40011000;` (then `UART1.status`, `UART1.Send('x')`). `at` is only a keyword after the name of a
  global declaration. Nothing is allocated or constructed; each one becomes a macro, wrapped in `#ifndef` so a
  host/test build can replace it with a RAM variable (`-DGPIOA_ODR=sim_odr`):
  `#define GPIOA_ODR (*(volatile uint32_t*)(uintptr_t)0x40020014)`. Public ones go in the unit's header, `private`
  ones in its .c. `sizeof(TIMERS)` is still the whole array.
- **Checks:** the address is a constant integer >= 0; no initialiser; a placed variable's type must be `volatile`;
  a placed object's class must have no constructor, destructor or embedded object, and every field must be
  `volatile` (the C struct is overlaid on the hardware); a local variable, parameter or field may not reuse the name
  of a placed variable (the macro would rewrite it). Placed objects are exempt from the big-object rules.
- **Casts:** a CONSTANT integer may be cast to a pointer, `(volatile uint32*)0x40020014` (written as
  `(volatile uint32_t*)(uintptr_t)0x40020014`). Integer variables to pointers and pointers to numbers are still errors.
- **Tests:** `tests\sema\ok_registers`, `err_registers` (13 errors); `tests\gen\registers` replaces the registers by
  RAM variables (`support\cl_flags.txt` holds the `-D` options), runs on the PC and checks the values; the runner then
  also compiles the generated C with the REAL register definitions (compile only) so a typo there cannot hide.
- Not covered: bit-field helpers, interrupt vectors/attributes, memory barriers, `volatile` on locals' optimisation
  details (they just pass through), pointer-to-integer casts (e.g. alignment checks).

## Interrupt handlers (v0.5.0, 2026-12-19)
`interrupt void Timer_Handler() { ticks++; }` - `interrupt` is a modifier like `private` (a contextual keyword:
only before a type at file level, so `int interrupt = 5;` still works).
- **Generated C:** `M_INTERRUPT(Timer_Handler) void Timer_Handler(void) {...}`, also on the prototype in the unit's
  header (handlers are public so the vector table can link to them). `mlib.h` defines `M_INTERRUPT(name)` as
  nothing (right for ARM Cortex-M, where a handler is a plain function with the vector's name); define it for your
  compiler in `mlib.h` or with `-D` (e.g. GCC AVR: `__attribute__((signal, used, externally_visible))`, handler
  named `__vector_N`). Because the macro is only defined if not already defined, a build can override it.
- **Signature rules:** returns `void`, no parameters, not `private`, a free function (a method or a variable
  after `interrupt` is a parse error), and nothing may call it (the hardware does).
- **Interrupt context.** Everything reachable from a handler through calls (functions, methods, constructors,
  destructors, including the ones run by object declarations and `new`/`delete`) is "interrupt context":
  - `new` / `delete` are errors (using the heap from an interrupt is unsafe);
  - a local object or array that would be heap-allocated (over `stack_object_limit`) is an error (checked by the
    generator, which knows the sizes);
  - **a global variable (scalar, array element, member of a value object) that is modified there must be
    `volatile`**, otherwise the main program may keep a stale copy and never see the change. Global OBJECTS are
    exempt (their fields would have to be volatile; not enforced), and so are writes through pointers.
  - Calls into extern C functions cannot be followed (e.g. `malloc` or `printf` called from a handler is not caught).
- **Tests:** `sema\ok_interrupts`, `err_interrupts` (9 errors), `err_interrupt_method`, `err_interrupt_var`;
  `gen\err_isr_heap`; `gen\interrupts` fires the handler from C code (`support\support.c` plays the hardware)
  and defines `M_INTERRUPT` from outside (`support\sim.h`, forced include) to prove the override works.
- Not covered: interrupt priorities, reentrancy analysis, stack-usage analysis. Critical sections: see below.

## Critical sections (v0.6.0, 2026-12-19)
`critical { ticks++; }` - interrupts are off inside the block (`critical` is a contextual keyword: only before `{`).
- **Generated C:** `{ M_CRITICAL_ENTER(mica_cs1); ...; M_CRITICAL_EXIT(mica_cs1); }`. The exit is registered with the
  same cleanup machinery as destructors, so it is also emitted before every `return` (the value is saved first),
  `break` and `continue` that leaves the block. Nested blocks use `mica_cs1`, `mica_cs2`, ... (each saves and restores
  its own state, so nesting is safe).
- **The two macros are NOT defined by default.** `M_CRITICAL_ENTER(state)` must declare and fill the variable `state`,
  `M_CRITICAL_EXIT(state)` restores it; define them in `mlib.h` or with `-D` (examples for ARM Cortex-M/CMSIS and GCC
  AVR are in `mlib.h`). A file that uses `critical` contains an `#error` unless they are defined: a silent
  "do nothing" default would be a data race nobody sees.
- **The compiler tells you where you need one.** A global that interrupt-context code modifies is "shared"
  (`VarDecl.isr_shared`). In code that is NOT reachable from a handler, outside any `critical` block:
  - a **read-modify-write** of a shared variable (`x++`, `x--`, `x += 2`, `x = x + 1`, `buf[i]++`) is an error:
    the interrupt can change it between the read and the write and the change is lost;
  - **any access wider than `atomic_size`** (mica.cfg, default 4 bytes; e.g. a `uint64` on a 32-bit chip) is an error:
    the interrupt can change it half-way through.
  A single read or write of a word-sized variable is allowed. Code reachable from a handler is assumed to run in
  interrupt context (no nesting), so it is not checked; a function called from both main code and a handler is treated
  as interrupt context. Not checked: check-then-act races (`if (flag) { flag = false; }`), globals shared between two
  handlers of different priority, shared global objects, accesses through pointers.
- **Tests:** `sema\ok_critical`, `err_critical` (6 errors), `ok_atomic8` (atomic_size = 8 silences the wide-access
  error); `gen\critical` counts the nesting depth with `crit_enter`/`crit_exit` and checks that `return`, `continue`,
  `break` and nesting all restore it; the runner also checks that compiling without the macros stops with the `#error`.

## User guide and examples (2026-12-19)
`GUIDE.md` is the user documentation; `README.md` points to it. Every program in the guide is a real file under
`examples\` (`hello`, `tour`, `blinky`; `grammar` is a showcase that uses every element of GRAMMAR.ebnf once) that `tests\run-tests.ps1` generates, builds with `/W4 /WX`, runs and compares
(test names `example-hello`, ...), so the guide cannot silently go out of date. The messages quoted in the guide's
"When Mica says no" table are the compiler's real output. If you change a message or a behaviour the guide describes,
update the guide too. (Writing it found one misleading message - a constant that does not fit said "the sign could
change" - which is now "the value 300 does not fit in 'uint8'".)

## `float` mapping (v0.7.1, 2026-12-19)
`float_type = float` (default) or `float_type = double` in `mica.cfg` (or `--set float_type=double`). Mica has one
floating-point type, `float`; the setting picks the C type it becomes. Everything follows it: the declared type,
literals (`0.1f` only for float), the `(float)`/`(double)` casts Mica writes for implicit int -> float conversions,
and the size estimates (a float is 4 or 8 bytes: class sizes, big-object limits, stack usage, `atomic_size` checks).
`sizeof(float)` is the real C size. Constructor names do not change (they use the Mica spelling `float`).
Tests: `gen\doubles` and `gen\floats32` build the same program both ways (`0.1*3` prints `0.30000000000000004` vs
`0.30000001192092896`; a 3-float class stays on the stack as float and goes to the heap as double under the same limit).
There is no separate `double` type in Mica.

## Stack usage analysis (v0.7.0, 2026-12-19)
`mica --check --stack-report main.mica` (also works together with generation). An ESTIMATE: Mica cannot see registers,
padding or inlining, so treat it as a guide and leave margin.
- **Frame of a function** = overhead (`call_overhead`, default 8; `interrupt_overhead`, default 32, for a handler)
  + parameters (arrays decay to a pointer; methods, constructors and destructors add `self`) + locals. Locals are
  scope-aware: the variables of a block stay alive while nested statements run, but sibling blocks, the two
  branches of an `if` and `switch` sections share space (only the largest counts). A local object or array that is
  heap-allocated (see big objects) costs one pointer.
- **Depth** = frame + the deepest callee. Callees include functions, methods, and the constructors and destructors that
  object declarations, `new` and `delete` run (also those of embedded objects). Global objects are constructed before
  `main` and destroyed after it, so they count towards `main`. A call into an extern C function costs `extern_stack`
  (default 64) unless its declaration says `stack N`: `extern "stdio.h" int printf(const char* fmt, ...) stack 512;`.
- **Worst case** = depth(`main`) + the deepest `interrupt_nesting` handlers (default 1), because a handler can fire
  while `main` is at its deepest. With no `main` only the handlers are added up.
- **Report** (`--stack-report`): the critical path of `main` and of each handler, the worst-case total, whether it fits
  `stack_size`, and every function's frame as overhead + parameters + locals. Recursion is listed with its cycle.
- **Budget:** with `stack_size = N` in `mica.cfg` it is an error if the worst case is over N (the message names `main`'s
  part and the handlers' part), and an error if there is recursion (the depth cannot be bounded). Without
  `stack_size` nothing is checked.
- **Hand-checked tests** (`tests\stack`): `report` (frames 16/36/36/12, main 76, handler 52, worst case 128),
  `features` (heap-allocated big local = a pointer, constructor/destructor chains, `stack 200` extern, two handlers
  together = 322), `budget_fits` (128 fits with 0 to spare), `err_budget`, `err_recursion`, `recursion_report`.
- Not modelled: stack used by temporaries and by evaluating call arguments, alignment padding, `critical` state
  variables, calls through function pointers (Mica has none), the stack of the C start-up code, a separate interrupt stack.

## Configuration (v0.3.0)
- **Search order** for the config files (`*.externs` and `mica.cfg`): 1. the folder named by the `MICA_CONFIG`
  environment variable if it exists (warning if it does not), otherwise the `config` folder next to `mica.exe` or
  in a parent folder of it; 2. the folder of each source file, then the current folder (these add to or override
  1.); 3. `--set setting=value` on the command line (overrides everything).
- `mica.cfg` format: `setting = value`, `#` or `//` comments. Errors are reported as `mica.cfg(line,1): error: ...`.
  Shipped example with all settings: `config\mica.cfg`.
- Not yet settings: `float`->`double` mapping, `bool` mapping, C standard, extra includes.

## `switch` (added 2026-12-19)
C#-style rules, plain C `switch` in the output: `case` values are constant integers/chars that
fit the switch value's type and are unique; at most one `default`; a non-empty section must end
in `break`/`return`/`continue` (no accidental fall-through; stacked labels `case 1: case 2:` are
fine); `break` leaves the switch, `continue` belongs to the enclosing loop.

## Semantic rules implemented (2026-12-19)
- Names: unknown names, duplicate declarations in a scope, duplicate params/members, `this` only in classes.
- Access: everything public by default; `private` members only inside their class, `private` classes/
  functions/globals only inside their file. Extern C functions are visible everywhere.
- Classes: no by-value self-containment (cycles), embedded fields need an accessible default constructor,
  constructors may be overloaded (distinct parameter lists), methods may not; at most one destructor;
  objects are never copied: no object parameters, return values or `a = b` (use pointers).
- Types / implicit conversions: same type; widening integers (signed->wider signed, unsigned->wider
  unsigned or wider signed); any integer -> float; integer constants that fit the target; `T*` -> `const T*`
  and `T*` -> `void*`. Everything else needs a cast: narrowing, sign change, float -> int, bool <-> number,
  `void*` -> `T*`, string literal (`const char*`) -> `char*`, dropping `const` or `volatile` from a pointer's
  target, pointer <-> number (only a constant integer -> pointer is allowed, for hardware addresses).
- Arithmetic follows C (promotion to int32 first), except mixing signed and unsigned of the same or larger
  width is an error unless a constant fits. `int n = sizeof(T)` is allowed.
- Common-bug rules: assignment used as a condition; expression statement with no effect; `new` result
  discarded; const assignment / const without initialiser; division by constant zero; missing return value /
  return path; `break`/`continue` outside loops; global initialisers must be constants.
- Compound assignment (`+=` ...) allows implicit narrowing of the result (like C) but not float -> int.
- Not checked yet: use of uninitialised variables, unreachable code, unused variables.

## Project layout (set up 2026-12-18)
- `Mica.sln`, `Mica\Mica.vcxproj` - Visual Studio 2026, toolset v145, C17, /W4 with
  warnings as errors, x64 Debug/Release. Output: `bin\x64\<cfg>\mica.exe`, `obj\`.
- `Mica\src\` - `token.[ch]`, `lexer.[ch]`, `main.c`.
- `tests\lexer\` - sample `.mica` inputs (valid and deliberately broken).
- `config\` - the default config: `std.externs` (stdio/stdlib/string functions) and `mica.cfg`.
- `Mica\src\` also has `config.[ch]` (mica.cfg parser), `sema.[ch]`, `codegen.[ch]`, `parser.[ch]`, `ast*.[ch]`.
- Build: `MSBuild.exe Mica.sln /p:Configuration=Debug /p:Platform=x64`
- Try: `bin\x64\Debug\mica.exe --dump-tokens tests\lexer\MyProgram.mica`
- Status: lexer, parser, semantic checks, C generator, config files, big/global objects, hardware registers,
  interrupt handlers, critical sections, stack-usage analysis done (v0.7.0).
- Usage: `mica [--out folder] [--line-directives] files...` (default out folder: `out`).
- **Extern files are loaded automatically** (v0.2.0; lookup order in "Configuration" above, `MICA_CONFIG` since
  v0.3.0). Later files override earlier declarations of the same function (an identical re-declaration is fine),
  so a project can adjust a default. An `.externs` file given explicitly on the command line still works.
  `--no-externs` switches it off, `--verbose` lists the files used. Auto-loaded extern units are not printed by
  `--dump-typed`. A warning is printed if no home config is found.
- Semantic checker: `Mica\src\sema.[ch]`. Command: `mica --check|--dump-typed files...`
  (all files = one program; pass `config\std.externs` for printf etc.).
- Tests: `powershell -File tests\run-tests.ps1` runs `tests\sema\` (expected errors are written
  as `// ERROR: text` on the line they occur; `*.typed.txt` are golden dumps of the checked tree) and
  `tests\gen\` (generate C, compare with `golden\`, compile with Visual Studio `/W4 /WX`, run, compare with
  `expected.txt`; a `mica.cfg` or `flags.txt` in a test folder sets its configuration/options) plus the
  `config_env` checks (MICA_CONFIG, `--set`). `-UpdateGolden` rewrites the golden files after you have
  reviewed a change. 46 test groups pass (Debug and Release builds, including the 4 example programs; `tests\stack\*` compare `--stack-report` output). A test folder's `support\` folder is copied next to
  the generated C: `test_support.h` = counting allocator, `cl_flags.txt` = extra compiler options, other files
  (`*.c`, `*.h`) are compiled/included (`/I.`).
- Parser (`parser.c`, `ast.h`, `arena.c`, `ast_print.c`): hand-written recursive descent.
  Pass 1 collects all class names from all files; pass 2 parses. Errors use
  setjmp/longjmp recovery (resync at `;` or a balanced `{ }`), so one run reports many errors.
  The AST lives in an arena (freed all at once).
- Command line: `mica --dump-tokens|--dump-ast|--check file1.mica [file2.mica ...]`
- Tests (manual so far): `tests\parser\all.mica` (every construct), `errors.mica`
  (14 deliberate errors), `multi_a/b.mica` (class in another file). A truncation
  run (219 cut-off copies of all.mica) caused no crashes.
- Grammar changes made while writing the parser: extern parameter names are optional
  (`extern int abs(int);`); at file level `Vec origin();` is an object if the `)` is
  followed by `;`, otherwise a function.
- SVN: `bin` and `obj` should be set as ignored (svn:ignore), not committed.

## Open items
- Hardware registers, interrupt handlers, critical sections and stack-usage analysis are supported (see their
  sections); not yet: memory barriers, bit-field helpers, pointer-to-integer casts, check-then-act race detection.
- `mica.cfg` settings still to add: `bool` mapping (always `<stdbool.h>` `bool` now), C standard, extra includes.
- Arrays share the object limits; a separate `array_limit` setting could be added if someone needs different values.
- Language and compiler final names (codename Mica; the folder is still `M`).
- Possible future: inheritance/virtual methods, `volatile`, dynamic arrays, ISR-safe allocation notes.

## Grammar showcase and three generator fixes (2026-12-19)
`examples\grammar` was written to use every production, keyword, operator and literal form of GRAMMAR.ebnf (checked
with a script, then by compiling and running it). Writing it found three real generator bugs, all fixed; the showcase
is their regression test:
* A class's C file did not include the header of its *own* source file, so a method using a global variable or
  function of that file failed to compile in C. `use_decl_unit` now also applies inside class code.
* A `private` global or function used by class code of the same file was `static` in the unit's `.c`, invisible to the
  class's own `.c`. Sema marks such names (`cg_export`) and codegen then treats them as ordinary (non-static) names.
  They are still not callable from other source files - the Mica rule is unchanged, only the C linkage differs.
* Pointer difference (`p - q`) is `int` in Mica but `ptrdiff_t` (64 bits) in C, which MSVC `/W4` rejected; it is now
  emitted as `(int32_t)(p - q)`.
