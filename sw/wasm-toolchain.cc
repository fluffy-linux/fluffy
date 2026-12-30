#!/sw/bash/bin/bash
# cc, gcc, c++, g++, cpp, clang, clang++: the WebAssembly world's compiler by
# its plain names, as makefiles say them, and by those with the target's
# prefix, as configure does.  clang takes its target, and what it
# is to be (a C++ compiler, a preprocessor), from the name it is called by.

# A library path in the environment is for the world's programs, as a test sets
# one for the library that was just built.  clang is x86_64's: by it, it would
# load that library in the place of its own (libffi's tests).
unset LD_LIBRARY_PATH

# As with gcc, a number that is too large for the integer it is converted to
# gives some integer.  Clang takes it that there is no such number, and leaves
# out a program's question whether it fits, (double) (uintmax_t) d == d (gawk's
# printf).
#
# A language that clang doesn't know (Ada, Fortran) it hands to its target's
# gcc.  Here that is clang again, which hands it on too, and so on until the
# memory is full (binutils' configure tries an Ada file).  So that gcc gets a
# name that nothing has, and such a file is an error.
name=${0##*/}
exec -a "wasm64-unknown-linux-gnu-${name#wasm64-unknown-linux-gnu-}" /sw/llvm/bin/clang \
    -ccc-gcc-name no-gcc-for-this-language -fno-strict-float-cast-overflow "$@"
