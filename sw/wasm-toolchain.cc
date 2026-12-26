#!/sw/bash/bin/bash
# cc, gcc, c++, g++, cpp, clang, clang++: the WebAssembly world's compiler by
# its plain names, as makefiles say them.  clang takes its target, and what it
# is to be (a C++ compiler, a preprocessor), from the name it is called by.
exec -a "wasm64-unknown-linux-gnu-${0##*/}" /sw/llvm-clang/bin/clang "$@"
