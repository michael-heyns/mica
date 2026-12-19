# Mica user guide

Mica is a small language for embedded and small PC programs. You write classes in a C#-like syntax;
the **`mica`** compiler checks them and writes plain, readable **C** that you build with your usual
C compiler (Visual Studio, GCC, an ARM or AVR toolchain...). There is no runtime, no garbage collector,
and nothing you did not ask for: the C you get looks like the C you would have written by hand.

This guide covers version 0.7.1. The design decisions behind it are in [DESIGN.md](DESIGN.md) and the
formal grammar is in [GRAMMAR.ebnf](GRAMMAR.ebnf). Every program in this guide is a real file under
[examples](examples), built and run by the test suite, so it works as shown.

**Contents**
1. [Getting started](#1-getting-started)
2. [The language by example](#2-the-language-by-example)
3. [Configuration](#3-configuration)
4. [Embedded programming](#4-embedded-programming)
5. [The generated C](#5-the-generated-c)
6. [Command-line reference](#6-command-line-reference)
7. [When Mica says no](#7-when-mica-says-no)
8. [What Mica does not have](#8-what-mica-does-not-have)
9. [Working on Mica itself](#9-working-on-mica-itself)

---

## 1. Getting started

### What you need
* **To build Mica:** Visual Studio 2026 with the "Desktop development with C++" workload.
* **To build the C that Mica writes:** any C99 compiler. Visual Studio's `cl` is what Mica is tested with.
  (GCC and Clang should work too, with `-funsigned-char`, but they have not been tried yet.)

### Build the compiler
```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" Mica.sln /p:Configuration=Release /p:Platform=x64
```
This produces `bin\x64\Release\mica.exe`. Mica finds its default configuration in a `config` folder next to
`mica.exe` or in one of its parent folders, so it works straight from the build tree. To install it somewhere
else, copy `mica.exe` and the `config` folder together (or set the `MICA_CONFIG` environment variable to the
folder that holds the configuration, see [section 3](#3-configuration)).

### Your first program
`examples\hello\MyProgram.mica`:

```csharp
class MyClass
{
    int var1;

    MyClass()
    {
        var1 = 10;
    }

    ~MyClass()
    {
    }

    int GetValue()
    {
        return var1;
    }

    void SetValue(int value)
    {
        var1 = value;
    }
}

int main(int argc, char* argv[])
{
    MyClass myclass();
    int v = myclass.GetValue();
    printf("Value v = %d\n", v);
}
```

Translate it:

```powershell
mica --out out MyProgram.mica
```

```
wrote out/mlib.h
wrote out/MyClass.h
wrote out/MyClass.c
wrote out/MyProgram.c
wrote out/mica_types.h
```

Build and run the C with Visual Studio (from an "x64 Native Tools" prompt):

```powershell
cl /nologo /std:c17 /J /Iout out\*.c /Fe:hello.exe
.\hello.exe
```

```
Value v = 10
```

`/J` makes `char` unsigned, which Mica needs (Mica's `char` is the same as `uint8`). With GCC or Clang
the option is `-funsigned-char`. If you forget it, the build stops with `error C2118: negative subscript` at the
line of `mlib.h` that declares `mica_char_must_be_unsigned`; the comment above that line explains the fix.

### What Mica wrote
`out\MyProgram.c` is the `main` function:

```c
int main(int argc, char* argv[])
{
    (void)argc;
    (void)argv;
    MyClass myclass;
    MyClass_Construct(&myclass);
    int32_t v = MyClass_GetValue(&myclass);
    printf("Value v = %d\n", v);
    MyClass_Destruct(&myclass);
    return 0;
}
```

* The object lives on the stack. Its constructor and destructor are called for you, the destructor
  even if you `return` early.
* `(void)argc;` keeps C compilers quiet about unused parameters.
* `int` became `int32_t`: on some microcontrollers a C `int` is only 16 bits, and Mica's `int` is always 32.

`out\MyClass.h` has the class as a plain C struct and the function prototypes; `out\MyClass.c` has the
function bodies. See [section 5](#5-the-generated-c) for all the file and naming rules.

### Several files
Give `mica` all the files of your program together. They share one namespace: a class in one file can be
used in any other.

```powershell
mica --out out main.mica shapes.mica
```

---

## 2. The language by example

The whole tour is `examples\tour\tour.mica`. It is shown in pieces below.

### Types

| Mica | Meaning |
|---|---|
| `bool` | `true` / `false` |
| `char` | the same as `uint8` (a byte; use it for text) |
| `int` | the same as `int32` |
| `int8` `uint8` `int16` `uint16` `int32` `uint32` `int64` `uint64` | fixed-size integers |
| `float` | one floating-point type; it becomes C `float` or `double` ([`float_type`](#3-configuration)) |
| `void` | no value (return type, or `void*`) |
| `T*` | pointer to `T` |
| `T name[N]` | array of `N` elements; `N` must be a constant |
| `const T`, `volatile T` | qualifiers; they belong to the base type, so `const char*` is a pointer to constant chars |
| a class name | an object type |

Literals: `1234`, `0xFF`, `0b0101`, `1.5`, `2e3`, `'a'`, `'\n'`, `'\x41'`, `"text"` (a `const char*`),
`true`, `false`, `null`.

### Classes

```csharp
class Account
{
    int balance;
    private int fee;                      // 'private': only the methods of Account can use it

    Account()
    {
        balance = 0;
        fee = 1;
    }

    Account(int opening)                  // constructors can be overloaded
    {
        balance = opening;
        fee = 1;
    }

    ~Account()
    {
        printf("closing account with %d\n", balance);
    }

    void Deposit(int amount)
    {
        balance += amount;
    }

    bool Withdraw(int amount)
    {
        if (amount + fee > balance)
        {
            return false;
        }
        balance -= amount + fee;
        return true;
    }

    int Balance() { return balance; }
}
```

* **Everything is public unless you write `private`.** On a class member, `private` means "only inside this
  class"; on a class, function or global variable it means "only inside this file". There is no `public`
  keyword; writing it is an error.
* Inside a method you use the fields and methods of the object directly (`balance`); `this` is also available.
* A class can have several constructors if their parameter lists differ, and at most one destructor.
  Methods cannot be overloaded.
* Fields cannot have initialisers: set them in the constructor.
* There is no inheritance.

### Objects are values

```csharp
int main()
{
    Account a(100);                       // an object that lives until the end of main
    a.Deposit(50);
    if (!a.Withdraw(500))
    {
        printf("withdraw refused, balance %d\n", a.Balance());
    }

    Account* heap = new Account();        // a heap object: you delete it yourself
    heap.Deposit(7);                      // '.' works on pointers too
    printf("heap balance %d\n", heap.Balance());
    delete heap;
    ...
```

* `Account a(100);` creates the object right there, on the stack, and calls the constructor. `Account a;` is the
  same as `Account a();`. When the scope ends (or you `return`, `break` or `continue` out of it) the destructor
  runs automatically.
* `new Account(...)` allocates from the heap and returns a pointer; `delete p;` runs the destructor and frees it.
  A pointer returned by `new` can be `null` if memory ran out: check it.
* You always write `.`, for objects and for pointers to objects. Mica writes `.` or `->` in the C.
* **Objects are never copied.** You cannot pass one to a function by value, return one, or assign one to another
  (`a = b`). Pass pointers: `void Print(Account* a)`.
* A class can contain other objects as fields. They are constructed first and destroyed last, automatically; a
  class used this way needs a constructor that takes no arguments (or none at all).
* A global object (`Account g(5);` outside any function) is constructed before `main` starts and destroyed after it
  ends. Do not make one global object depend on another having been constructed first.

### Statements and operators

`if`/`else`, `while`, `do`/`while`, `for` (with `int i` declared in it), `break`, `continue`, `return`, blocks,
and `switch` (below). The operators are the ones C has, with the same precedence: arithmetic, comparison,
`&& || !`, bit operators, `<< >>`, `?:`, assignment and `+= -= ...`, `++ --`, `& *` for addresses and pointers,
casts `(T)x`, and `sizeof(x)` or `sizeof(T)`.

```csharp
const char* Describe(int code)
{
    switch (code)
    {
        case 0:
            return "ok";
        case 1:
        case 2:
            return "warning";
        default:
            return "error";
    }
}
```

`switch` follows the C# rules, so it cannot fall through by accident: a section with statements must end in
`break`, `return` or `continue`. Several labels on one section (`case 1: case 2:`) are fine, `case` values must
be constants and different from each other, and `switch` needs an integer or `char`.

Mica also refuses code that is almost certainly a mistake: `if (x = 3)`, an expression with no effect (`n + 1;`),
forgetting to return a value, `break` outside a loop, and so on (see [section 7](#7-when-mica-says-no)).

### Numbers: what converts by itself, and what needs a cast

```csharp
    uint8 small = 200;
    int wide = small + 100;               // widening is automatic
    uint8 back = (uint8)wide;             // narrowing needs a cast: 300 becomes 44
    printf("wide %d back %d\n", wide, (int)back);

    float ratio = 3;
    ratio = ratio / 4;
    printf("ratio %.2f %s\n", ratio, Describe(2));
```

Mica is strict, because lost bits and wrong signs are the commonest hidden bugs in C.

| From -> to | |
|---|---|
| a smaller integer to a bigger one (`uint8` -> `int`, `int8` -> `int32`) | automatic |
| an unsigned integer to a bigger signed one (`uint16` -> `int32`) | automatic |
| any integer to `float` | automatic |
| a constant that fits (`uint8 x = 200;`) | automatic |
| a bigger integer to a smaller one (`int` -> `uint8`) | **cast needed** |
| signed <-> unsigned of the same size (`int32` -> `uint32`) | **cast needed** |
| `float` -> integer | **cast needed** (the fraction is lost) |
| `bool` <-> number | **cast needed** |
| `T*` -> `const T*`, `T*` -> `void*` | automatic |
| `void*` -> `T*`, `const T*` -> `T*`, one pointer type -> another | **cast needed**, and not always allowed |
| a string literal to `char*` | not allowed: use `const char*` |

Arithmetic follows C (small integers are promoted to `int` first), with one extra rule: **mixing a signed and an
unsigned number of the same size is an error** (`int < uint32` silently gives wrong answers in C), unless one side
is a constant that fits. Cast one side to say what you mean.

A cast can never remove `const` or `volatile`, and a pointer can never become a number, with one exception: a
**constant** can become a pointer, for hardware addresses (`(volatile uint32*)0x40020014`).

### Functions, `main` and C libraries

Functions live outside classes. `main` is `int main()` or `int main(int argc, char* argv[])`.

To call a C function you tell Mica its signature in an **extern declaration**:

```csharp
extern "stdio.h" int printf(const char* fmt, ...);
extern "stdlib.h" void* malloc(uint32 size);
```

The quoted text is the header Mica will `#include` in the generated C, only in the files that use the function.
You rarely write these yourself: the standard ones are already in `config\std.externs`, and your own go in a
`*.externs` file next to your sources (see [section 3](#3-configuration)). That is why `printf` just works.

### Names

Contextual words (`at`, `interrupt`, `critical`, `stack`) are only special in one position and can be used as
ordinary names elsewhere. Names that would break the generated C are refused: the C keywords that Mica does not
use (`long`, `short`, `static`, `struct`, `union`, `enum`, `goto`, `register`, `auto`, `double`, ...), `self`,
`NULL`, anything starting with `mica_`, and `M_ALLOC` / `M_FREE`.

---

## 3. Configuration

Mica reads two kinds of configuration files, and finds them automatically.

* **`*.externs`**: declarations of C functions you can call (the `extern` lines above).
* **`mica.cfg`**: settings, one `name = value` per line. `#` and `//` start a comment; sizes may end in `K`
  (`4K` = 4096).

### Where they are found
Later sources override earlier ones, setting by setting (and function by function for externs):

1. The **home folder**: the folder named by the `MICA_CONFIG` environment variable if it is set; otherwise the
   `config` folder next to `mica.exe` (or in one of its parent folders). It holds `std.externs` and `mica.cfg`.
2. The folder of **each source file**, and the folder you run `mica` from. This is where a project keeps its own
   `mica.cfg` and `*.externs`.
3. **`--set name=value`** on the command line, which overrides everything.

`mica --verbose` lists the files it used. `--no-externs` stops it loading `*.externs` files.

### Settings

The defaults are in `config\mica.cfg`, which explains each one.

| Setting | Default | What it does |
|---|---|---|
| `stack_object_limit` | 0 (off) | Local objects and arrays bigger than this many bytes live on the **heap**, not the stack |
| `global_object_limit` | 0 (off) | The same for global objects and arrays (allocated at program start) |
| `pointer_size` | 4 | Size of a pointer on your target, for size estimates |
| `atomic_size` | 4 | Bytes the processor reads or writes in one step (1, 2, 4 or 8) |
| `float_type` | `float` | The C type Mica's `float` becomes: `float` or `double` |
| `stack_size` | 0 (off) | A stack budget in bytes; the estimate must fit, and recursion is an error |
| `call_overhead` | 8 | Stack bytes each call costs (return address, saved registers) |
| `interrupt_overhead` | 32 | Stack bytes pushed when an interrupt starts |
| `interrupt_nesting` | 1 | How many interrupt handlers can be active at once |
| `extern_stack` | 64 | Stack bytes assumed for a call into a C function Mica cannot see |

Setting a wrong value is reported with the file and line, for example
`mica.cfg(3,1): error: pointer_size must be 2, 4 or 8, not 3`.

### Declaring your own C functions
A `*.externs` file is ordinary Mica containing only `extern` lines:

```csharp
// local.externs
extern "hal.h" void wait_for_interrupt();
extern "stdio.h" int printf(const char* fmt, ...) stack 512;   // 'stack N': this C function uses about 512 bytes
```

If you declare a function that the default configuration also declares, yours replaces it. That lets a project
adjust a default (for example the return type it expects from a library function).

---

## 4. Embedded programming

Everything in this section is designed for small processors, and every example below runs on a PC too, with a
pretend chip, so you can test your logic before it is on the hardware.

### Big objects and arrays go to the heap
A big local array is the classic way to overflow a small stack. Set a limit and Mica moves anything bigger to
the heap for you, freeing it again on every way out of the scope. Your Mica code does not change.

```
# mica.cfg
stack_object_limit  = 256
global_object_limit = 1K
pointer_size        = 4
```

* Only objects and arrays that exceed the limit move; small ones stay on the stack. `const` arrays (lookup
  tables) are never moved, so they stay in read-only memory.
* `mica --verbose` lists the size Mica estimated for each class and the arrays it moved.
* Mica estimates class sizes itself (using `pointer_size` and natural alignment). For every class it judged small,
  the generated C contains a compile-time check, so a wrong estimate stops the build instead of overflowing the
  stack.
* If the heap runs out, `M_ALLOC_FAILED` in `mlib.h` is called. It defaults to `abort()`; change it to halt, reset
  or log. It must not return.
* The heap is not safe to use from an interrupt, so Mica reports any code an interrupt handler can reach that
  would allocate (see below).

### Hardware registers
Declare a register with its address. Nothing is allocated; the C gets a macro, exactly like a vendor header:

```csharp
volatile uint32 GPIOA_ODR at 0x40020014;
const volatile uint32 GPIOA_IDR at 0x40020010;      // read-only
volatile uint32 TIMERS[4] at 0x40000000;            // a block of registers
Uart UART1 at 0x40011000;                           // a peripheral described by a class
```

```c
#define GPIOA_ODR (*(volatile uint32_t*)(uintptr_t)0x40020014)
```

* `volatile` tells the C compiler never to cache or drop an access. A placed variable must be `volatile`, must have
  a constant address, and cannot have an initialiser.
* A **peripheral object** (`Uart UART1 at ...`) is a class laid over the hardware: it may have methods, but no
  constructor or destructor (hardware is not constructed), and every field must be `volatile`.
* A register's name cannot be reused for a local variable, parameter or field.
* Every register macro is wrapped in `#ifndef`, so a PC test build can replace a register with an ordinary
  variable: `-DGPIOA_ODR=sim_odr`.
* `volatile` can never be cast away, and the only integer that may become a pointer is a **constant**
  (`(volatile uint32*)0x40020014`).

### Interrupt handlers

```csharp
interrupt void SysTick_Handler()
{
    ticks++;
}
```

`interrupt` marks a function that the hardware calls. Mica checks that:

* it returns `void`, takes no parameters, is a plain function (not a method), is not `private`, and is never
  called from your code;
* nothing it can reach (it, and every function, method, constructor and destructor it calls) uses `new` or
  `delete`, or has a local that would be heap-allocated;
* **every global variable it modifies is `volatile`**, so the main program cannot keep a stale copy.

In the C, the handler gets `M_INTERRUPT(SysTick_Handler)` in front of it. `mlib.h` defines that as nothing
(right for ARM Cortex-M, where a handler is a plain function named like its vector table entry); define it for
other chips, for example `__attribute__((signal, used, externally_visible))` for GCC on AVR.

### Critical sections

```csharp
void Advance(uint32 n)
{
    critical                                  // 'ticks += n' reads and writes: an interrupt must not slip in
    {
        ticks += n;
    }
}
```

`critical { ... }` switches interrupts off for its body and puts the previous state back on every way out,
including `return`, `break` and `continue`. You tell Mica how to switch interrupts off by defining two macros
in `mlib.h` (or with `-D`); the build stops with a clear `#error` if you use `critical` without them:

```c
// ARM Cortex-M (CMSIS)
#define M_CRITICAL_ENTER(s)  uint32_t s = __get_PRIMASK(); __disable_irq()
#define M_CRITICAL_EXIT(s)   __set_PRIMASK(s)
```

**Mica tells you where you need one.** For a variable that an interrupt handler modifies, ordinary code outside a
`critical` block may not:

* read-modify-write it (`ticks++`, `ticks += 2`, `ticks = ticks + 1`): the interrupt can land between the read and
  the write and its change is lost;
* touch it at all if it is wider than `atomic_size` (a `uint64` on a 32-bit chip): the interrupt can change it
  half-way through.

A single read or write of a word-sized variable is fine, so `while (!pending)` and `pending = false` need no
protection.

### Stack usage

```powershell
mica --check --stack-report main.mica
```

```
stack usage estimate, in bytes (Mica cannot see what the C compiler does: treat it as a guide)
  call overhead 8, interrupt entry 32, extern call 64, interrupt nesting 1
  main: 80
      main (16) -> wait_for_interrupt [extern] (64)
  interrupt SysTick_Handler: 32
      SysTick_Handler (32)
  worst case: main 80 + 1 interrupt handler 32 = 112
  stack_size 256: fits (144 bytes to spare)
  frames (overhead + parameters + locals):
      SysTick_Handler            32 = 32 + 0 + 0
      Ticks                       8 = 8 + 0 + 0
      Advance                    12 = 8 + 4 + 0
      main                       16 = 8 + 0 + 8
```

Mica adds up the frames along the deepest call chain of `main` and puts the deepest interrupt handler(s) on top,
because a handler can fire while `main` is at its deepest. It follows the constructors and destructors that
objects run, counts a heap-allocated local as one pointer, and lets blocks that cannot be active at the same time
share space. A call into a C function costs `extern_stack` unless the declaration says `stack N`.

Set `stack_size = 256` in `mica.cfg` and the estimate becomes a **budget**: going over it is an error that names
`main`'s share and the handlers' share, and so is recursion, because its depth cannot be bounded.

It is an **estimate**: Mica cannot see registers, padding or inlining. Leave margin, and measure the real stack on
the target if it is tight.

### `float` or `double`
`float_type = double` makes Mica's `float` a C `double` everywhere: declarations, literals, the casts Mica writes,
and every size estimate. The same program then gives more precise results and takes twice the memory for each
`float`. On chips without a double-precision FPU keep the default.

### A complete example: blinky
`examples\blinky` is a small firmware that uses all of the above. It toggles an LED every 3 timer ticks.

`main.mica`:

```csharp
// Blinky: toggles an LED every 3 timer ticks.
// The register address is a made-up one, in the style of a typical microcontroller.

volatile uint32 GPIOA_ODR at 0x40020014;      // output data register: bit 5 drives the LED
volatile uint32 ticks;                        // counted by the timer interrupt

interrupt void SysTick_Handler()
{
    ticks++;
}

uint32 Ticks()
{
    return ticks;                             // reading a word-sized value is atomic
}

void Advance(uint32 n)
{
    critical                                  // 'ticks += n' reads and writes: an interrupt must not slip in
    {
        ticks += n;
    }
}

int main()
{
    uint32 last = 0;
    for (int blinks = 0; blinks < 4; blinks++)
    {
        while (Ticks() - last < 3)
        {
            wait_for_interrupt();             // on the real chip: sleep until the next interrupt
        }
        last = Ticks();
        GPIOA_ODR ^= 1 << 5;                  // toggle the LED
        printf("tick %d: LED is %s\n", (int)last, (GPIOA_ODR & (1 << 5)) != 0 ? "on" : "off");
    }
    Advance(100);
    printf("after Advance: %d\n", (int)Ticks());
    return 0;
}
```

`mica.cfg` (next to the source): the whole program must fit in 256 bytes of stack.

```
stack_size = 256
```

`local.externs`: the one C function it uses besides the standard ones.

```csharp
extern "hal.h" void wait_for_interrupt();
```

**On the real chip** you would: put `#define M_CRITICAL_ENTER`/`M_CRITICAL_EXIT` in `mlib.h`; write `hal.h` with
`void wait_for_interrupt(void)` calling `__WFI()`; and link the generated `SysTick_Handler` into your vector table
(on Cortex-M just by its name). `main.mica` does not change.

**On the PC** the example runs against a pretend chip (`examples\blinky\support`): the register is an ordinary
variable (`#define GPIOA_ODR sim_odr`), the critical-section macros do nothing, and `wait_for_interrupt()` simply
calls the handler once. Running it prints:

```
tick 3: LED is on
tick 6: LED is off
tick 9: LED is on
tick 12: LED is off
after Advance: 112
```

### The grammar showcase
`examples\grammar` (three `.mica` files plus a pretend chip in `support\`) uses **every element of
`GRAMMAR.ebnf` at least once**: every statement, every operator, every literal form, every kind of declaration,
`extern` in all its forms, registers, `interrupt` and `critical`. The comments name the grammar rule each line
shows. It does nothing useful and is not a style example - use it as a look-up when you wonder how some piece of
the language is spelled. It builds and runs like the others.

---

## 5. The generated C

### Files
| File | Contents |
|---|---|
| `<Class>.h`, `<Class>.c` | one pair per class: the struct, the prototypes, the code |
| `<source>.c` (and `<source>.h`) | the functions and global variables of each `.mica` file; the header only if something in it is public |
| `mica_types.h` | forward declarations of all classes, so headers can refer to each other |
| `mlib.h` | common includes and the macros you can customise (below) |

Files whose content did not change are not rewritten, so your build does not recompile for nothing.
Every generated file starts with a "Generated by Mica ... do not edit" comment.

### Names
| Mica | C |
|---|---|
| class `Foo` | `struct Foo_T`, typedef `Foo` |
| constructor | `Foo_Construct`; with several constructors the others get their parameter types: `Foo_Construct_int_charP` |
| destructor | `Foo_Destruct` |
| method `Bar` | `Foo_Bar(Foo* self, ...)` |
| `new Foo(a)` | `Foo_New(a)`; `delete p;` is `Foo_Delete(p);` |
| `private` function, method or constructor | `static`, and left out of the header |
| `int`, `char`, `uint8` | `int32_t`, `char`, `uint8_t` |

### `mlib.h`
Mica writes `mlib.h` once and then leaves it alone, so you can edit it. These are the macros it defines (and
what to change them to):

| Macro | Default | Change it to |
|---|---|---|
| `M_ALLOC(size)`, `M_FREE(ptr)` | `malloc`, `free` | your own allocator (or pass `-DM_ALLOC=...` to the C compiler) |
| `M_ALLOC_FAILED(size)` | `abort()` | what to do when the heap is exhausted (must not return) |
| `M_INTERRUPT(name)` | nothing | your compiler's interrupt attribute |
| `M_CRITICAL_ENTER(s)`, `M_CRITICAL_EXIT(s)` | **not defined** | how to disable and restore interrupts |

If a newer Mica needs something your `mlib.h` lacks, it does not overwrite your file: it writes `mlib.h.new` and
tells you to merge the differences.

### Building the C
* C99 or later. With Visual Studio: `cl /std:c17 /J /I<out> <out>\*.c`.
* `char` must be unsigned (`/J` for Visual Studio, `-funsigned-char` for GCC and Clang).
* Add the folder with the generated files to the include path.
* Mica's output compiles without warnings at Visual Studio's `/W4 /WX`; unused-variable warnings for variables
  *you* did not use are left in on purpose.

### Warnings that point at your Mica source
`mica --line-directives` writes `#line` before every statement, so C compiler messages and debugger steps refer to
the `.mica` file and line instead of the generated C:

```
demo.mica(4): warning C4189: 'forgotten': local variable is initialized but not referenced
```

It is off by default because it makes the C noisier to read.

---

## 6. Command-line reference

```
mica [options] <file.mica> [more files...]
```

| Option | Meaning |
|---|---|
| *(none)* | check the files, then write the C files |
| `--out <folder>` | where to write the C files (default `out`) |
| `--check` | check only; write nothing |
| `--stack-report` | print the stack usage estimate (works with the default mode and `--check`) |
| `--line-directives` | write `#line` directives |
| `--set name=value` | set a setting; overrides every `mica.cfg` |
| `--verbose` | list the configuration files used, and the size decisions |
| `--no-externs` | do not load `*.externs` files |
| `--dump-typed` | print the checked syntax tree with the type of every expression |
| `--dump-ast` | print the syntax tree (parse only) |
| `--dump-tokens` | print the tokens |

The exit code is 0 on success, 1 if there were errors in your program, and 2 for a bad command line. Errors are
printed as `file(line,column): error: message`, which Visual Studio turns into clickable links. Mica keeps going
after an error, so one run shows many of them.

---

## 7. When Mica says no

Mica is deliberately strict. These are the messages you will meet first, with what they mean:

| Message | What to do |
|---|---|
| `cannot convert 'int32' to 'uint8' in the initialiser of 'small': the value 300 does not fit in 'uint8'; write a cast if you want it truncated: (uint8)expr` | the constant is too big for the type: use a bigger type, or cast |
| `cannot convert 'int' to 'uint8' ...: the sign could change the value; write a cast: (uint8)expr` | the types differ in size or sign: cast, to show you meant it |
| `mixing signed 'int32' and unsigned 'uint32' with '<' can silently give wrong results; cast one operand ...` | cast one side so both have the same signedness |
| `cannot convert 'float' to 'int' ...: the fraction would be lost; write a cast: (int)expr` | cast, accepting that the fraction is dropped |
| `an assignment is used as a condition; did you mean '=='?` | `if (x = 3)` is almost always a typo |
| `this 'case' section would fall through into the next one; end it with 'break', 'return' or 'continue'` | add the `break` |
| `'secret' is marked 'private', so it can only be used inside class 'Counter'` | use a public member, or move the code into the class |
| `unknown name 'unknown'` | a typo, or a C function without an extern declaration |
| `this expression has no effect` | `n + 1;` does nothing: assign it or remove it |
| `cannot convert 'const char*' to 'int' in argument 1 of 'Next': a pointer cannot be used as a number` | wrong argument type |
| `'ticks' is modified in code that runs in interrupt handler 'H', so it must be 'volatile'` | declare it `volatile` |
| `'ticks' is also modified by interrupt handler 'H', so this read-modify-write must be inside a 'critical' block` | wrap the statement in `critical { }` |
| `estimated worst-case stack use is 128 bytes (main 76 + 1 interrupt handler 52), over stack_size = 100` | reduce stack use, or raise the budget |
| `no constructor of 'Foo' accepts (int32, int32)` | the arguments do not match any constructor of `Foo` |

---

## 8. What Mica does not have

By design Mica stays small. There is no inheritance or virtual methods, no templates, no method or function
overloading (constructors can be overloaded), no operator overloading, no exceptions, no namespaces or `using`,
no `enum`, `struct` or `union` (use classes and `const` values), no `goto`, no strings other than `const char*`,
and no garbage collector. Objects cannot be copied.

Not done yet: memory barriers, bit-field helpers, pointer-to-number casts (other than constant addresses),
detection of check-then-act races (`if (flag) { flag = false; }`), interrupt priorities, and a `bool` mapping
setting. GCC and Clang have not been tried on the generated C.

---

## 9. Working on Mica itself

```powershell
# build
MSBuild.exe Mica.sln /p:Configuration=Debug /p:Platform=x64
# run all the tests (the checker, the generator, the stack analysis, the examples)
powershell -File tests\run-tests.ps1
```

The test runner builds the generated C of every test with Visual Studio's compiler at its strictest warning
level, runs it, and compares the output. Expected compile errors are written next to the code they belong to:
`x = y;   // ERROR: unknown name 'y'`. `-UpdateGolden` rewrites the saved expected files after you have reviewed
a change. See [DESIGN.md](DESIGN.md) for how the compiler is built and why each decision was made.

| Folder | Contents |
|---|---|
| `Mica\src` | the compiler: lexer, parser, checker (`sema.c`), C generator (`codegen.c`), config |
| `config` | the default `std.externs` and `mica.cfg` |
| `examples` | the programs from this guide |
| `tests` | the test suites and the runner |
