# How a Linux program in WebAssembly works

Fluffy's packages are compiled for two machines: `x86_64`, and `wasm64`, which
is WebAssembly.  The second runs in a browser's tab, on Linux itself: the
kernel is [Unkernel](https://github.com/pithings/unkernel), Linux compiled to
WebAssembly, with changes of ours.  A program there is an ordinary Linux
program.  It has a process of its own, files, signals, threads and shared
libraries, and glibc is its C library.  `bash`, `python`, `git` and the Xfce
desktop run, from the same recipes as on a PC.

Nothing is emulated: the browser compiles each program to machine code, as it
does with any WebAssembly.

This page says how that works, for somebody who knows Linux and has heard of
WebAssembly.  The details are in the code, which is linked at the end.

## What WebAssembly lacks

A WebAssembly module is a set of functions, a memory (one array of bytes) and a
table (an array of functions, for calls through a pointer).  Four things that a
Unix program takes for granted are missing:

- **The stack can't be seen.**  Calls and most variables live on a stack of the
  engine's own.  A program can neither read nor copy it, so there is no `fork`.
- **Nothing interrupts a program.**  There are no signals and no timer.
- **There are no pages.**  A memory has no holes, no protection, and can't share
  a part with another one.
- **A module can't load another.**  Somebody outside has to do that.

The rest of this page is mostly the answers to these four.

## A file

Programs, shared libraries and `ld.so` are one kind of file.  It is a
WebAssembly module and an ELF file at once:

```
 module's header │ "linux.elf": an ELF file │ the code, as WebAssembly │ "resume": a second module
```

- **The first section holds an ELF file** with everything but the code: data,
  names, versions, relocations, the list of needed libraries.  So `ld.so`,
  `nm`, `readelf` and symbol versions work as they always did.
- **The code is ordinary WebAssembly**, which the engine compiles.  In the ELF
  file, an address from 4 GiB on means a function: 4 GiB + *k* is the file's
  *k*-th place in the table.
- **The last section is a second module.**  It rebuilds the program's stack;
  see *fork*, below.

The kernel knows such a file by its first bytes, as it knows a script by `#!`.

## A process

A process is a memory, a table, and an *instance* of each file it uses: the
file's code, bound to this memory and this table.

- **Addresses.**  Pointers and `long` have 64 bits, but the memory is at most
  4 GiB, less on a phone.  The kernel gives memory at `mmap`, always at the end
  of what the process has, and answers `ENOMEM` at the limit.
- **exec.**  The kernel reads the ELF part, puts the data of the program and of
  `ld.so` into the memory, and enters `ld.so`.  That reads each library's data
  into memory it got by `mmap`, and asks the kernel for an instance of its code:
  the only system call that Linux doesn't have elsewhere.  Everything else is
  glibc as it is.
- **All functions in the table have one type.**  C programs call functions by
  types that aren't quite theirs (GTK does it all the time), which WebAssembly
  refuses.  So a function in the table takes sixteen numbers of 64 bits and
  gives one back, and the compiler's real signature is used only where the call
  is direct.

## A system call

The program and the kernel are in the same thread, the program's functions on
top of the kernel's on one stack.  A system call is a function call from one
module into another, and cheaper than on a PC: `getppid` takes 0.06 µs.  The
numbers and structures are arm64's.

The kernel can't see a program's memory: it is a different one from its own.  A
small module, made for each process, has both, and copies between them.  Only
that module can.

## fork

This is the hard one, as the stack can't be copied.  So the program puts it
away itself:

1. The kernel answers the system call not with a result but with *save*.
2. Each function on the stack then writes its variables into the program's own
   memory, and returns.  When the last one has returned, nothing of the program
   is left on the engine's stack: all of it is in its memory.
3. The kernel copies the memory.
4. In both copies the second module builds the stack again, function by
   function, up to the system call, which now returns: 0 in the child, its
   number in the parent.

The compiler knows nothing of this.  The linker prepares each function that can
be on the stack during a system call.  A program that never forks pays little
for it, since the way through is chosen only when the kernel asks.

The same way out serves `execve`, and moving a program to another processor.

`posix_spawn`, `system`, `popen` and threads don't need it.  A thread is a
second set of instances on the same memory.

## Signals and time

As nothing interrupts WebAssembly, programs have to look up now and then.  The
linker puts a look into every loop: is the word at address 16 set?  Another
thread sets it when the kernel wants the program, because its time is up or a
signal has come.  The look costs about 2 %.

So a signal's handler runs at the end of a system call or at a loop's look,
never between two other instructions.

A crash is a WebAssembly *trap*, and becomes the signal it would be elsewhere:
beyond the memory `SIGSEGV`, a division by zero `SIGFPE`, an uncaught C++
exception `SIGABRT`.

## Several processors

Each processor is a thread of the browser's, with its own instances of a
process, all on the same shared memory.  A program that computes leaves its
stack, as for `fork`, when another processor is idle, and goes on there.

## What a program leaves behind

Making instances takes ten times as long as everything else in a `fork`.  So
when a process ends, the next one that starts the same files gets its memory,
cleared, and its instances.

That is only right if the last one can't have changed them.  The rule: a process
in which only the system's own files ran leaves both.  Those are files on a
read-only file system that nobody but root can mount, as every package is.  If
any other code ran, its instances stay only if it can't change them: it has been
read for that.  Its memory stays in any case, cleared as far as that code could
reach.  (`kw_prog_installed` in the kernel, `prog-user.ts` beside it.)

## A program that a user brings

It may have no looks in its loops, or clear the word that it looks at.  So it
isn't trusted to look: when such a file is first loaded, a counter is put into
its code, which it can't reach, and which hands the processor back again and
again.  Then it can always be interrupted and killed.  That takes about 40 ms
for each megabyte, once per file.  The rewriter is upstream's,
[Unkernel's own](https://github.com/pithings/unkernel/pull/448).

## What can't work

- **Memory that two processes share.**  `MAP_SHARED` is a copy that is written
  back.  Locks between processes, and pictures passed in shared memory, have to
  go another way.
- **Protection of pages.**  A write through a null pointer isn't noticed, and
  there are no guard pages.
- **Machine code made at run time**, as a JIT makes it.
- **Hundreds of programs at once.**  Chrome gives a tab 1 TiB of addresses, and
  on a PC each program's memory takes 8 GiB of them: there is room for about
  120.  Xfce has 45.
- **Very deep recursion.**  The engine's stack has about 1 MB.
- **Looking at one's own stack:** `backtrace`, `makecontext`.
- **Other rounding modes** than to the nearest.

## How it is built

A finished x86-64 Fluffy builds all of it.  The compiler is clang with some
changes, the C library glibc with a port, and the linker our own.  To
`configure`, Meson, CMake and cargo it looks like an ordinary cross toolchain:

```
wasm64-unknown-linux-gnu-gcc hello.c -o hello
```

A package's own tests run too: on the PC, with every program of the package
started in a small Unkernel machine beside them.  What can't work there is left
out by name, with the reason.

## gcc

GNU's compiler can't make WebAssembly.  So `gcc` here, itself a WebAssembly
program, makes aarch64 code, and that runs *inside* a WebAssembly process: on
its memory, with its libraries.  There is no second set of libraries.  A
program that gcc has made calls this world's `libc.so.6` and GTK, and Python
loads a module that gcc has made.

- **The processor** is a library, `liba64run.so`: Unkernel's emulator, which
  the kernel has too.  An address is itself, for both kinds of code.
- **A function's address** is its place in the process's table, for both kinds
  of code.  gcc takes every function's address from the object's table of
  addresses (the GOT), where `ld.so` writes it.  When aarch64 code jumps to such
  a small number, that is a call into the other world.
- **A call** is what all functions in the table have: sixteen numbers, and one
  back.  Our gcc calls like that among its own functions too, so nobody has to
  know what a function takes, `printf` included.  Structures lie in memory, as
  in WebAssembly's C ABI; `char` and `wchar_t` are signed, as there.
- **The file.**  `ld` makes an aarch64 program or library, and one step more
  makes it a file like any other here.  The ELF file keeps the aarch64 code, as
  data.  Each function that others can reach gets a *doorway*, a WebAssembly
  function of some 80 bytes, and in the ELF file the doorway's address.  Then
  the kernel and `ld.so` see nothing special: constructors, `dlopen`, versions,
  thread-local data, `fork`, threads and signals are as elsewhere.

gcc brings two libraries of its own, `libgcc` and `libstdc++`, made by itself.
What can't work: `-static`; an exception of C++ that passes through functions of
the other world; vectors as arguments between the two; more than seven named
arguments before `...`.  What isn't made yet: `-fopenmp`, `--coverage` and
atomics of 16 bytes, whose libraries gcc has elsewhere (libgomp, libgcov,
libatomic).  And such code is interpreted: a program that computes
by itself takes 25 to 100 times as long as on the PC, one that lets the
libraries work hardly longer.

The recipes are `sw/gcc` and `sw/a64run`; gcc's own changes are four commits on
[gcc, `fluffy/releases/gcc-16.2.0-wasm64-parts`](https://github.com/fluffy-linux/gcc/tree/fluffy/releases/gcc-16.2.0-wasm64-parts).

## How fast it is

On one PC (Intel i7-6700K, Chrome 158), December 2026:

| | here | natively |
|---|---|---|
| Xfce, from `xfce` to the finished desktop, a later start | 2.3 s | 0.8 s |
| the first start ever | 4.7 s | 1.3 s |
| `fork`, exit, wait | 0.2 ms | 0.09 ms |
| a pipeline of three | 1.9 ms | 0.8 ms |

The desktop's tab holds 1.5 to 2.1 GB.

## Where the code is

| | |
|---|---|
| the kernel's half | [`arch/wasm/kernel/prog.c`, `progs.c`, `binfmt_wasm.c`](https://github.com/fluffy-linux/linux/tree/fluffy/v7.4-wasm64/arch/wasm/kernel) |
| the browser's half | [`js/core/prog.ts`, `progs.ts`](https://github.com/fluffy-linux/unkernel/tree/fluffy/v0.3.0-261228-f14432f/js/core) |
| the linker | [wasm64-ld](https://github.com/fluffy-linux/wasm64-ld): `src/main.rs` begins with how a file is made, `src/park` prepares `fork` |
| the compiler | [llvm-project, `fluffy/llvmorg-22.1.8-wasm64`](https://github.com/fluffy-linux/llvm-project/tree/fluffy/llvmorg-22.1.8-wasm64) |
| the C library | [glibc, `sysdeps/wasm`](https://github.com/fluffy-linux/glibc/tree/fluffy/glibc-2.44-wasm64/sysdeps/wasm) |
| the recipes | here: `sw/wasm-toolchain`, `sw/wasm-build`, `sw/wasm-machine` |

The kernel's half began from drafts of Unkernel's author, which run WASI
programs the same way, on their task's own stack.  `fork`, signals' handlers,
shared libraries and glibc are ours.
