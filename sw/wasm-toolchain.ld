#!/sw/bash/bin/bash
# wasm64-unknown-linux-gnu-ld, the name by which clang looks for its linker:
# sw/wasm64-ld's, told of the sysroot.  clang can't tell it: it knows no
# sysroot, only directories in one (sw/llvm: WASM_LINUX_*).  But glibc's
# libc.so is a list that names its files by their places in /sw, and in a
# build x86_64's are there; the world's own are beside the list, in
# /sysroot/sw.
exec /sw/wasm64-ld/bin/wasm64-unknown-linux-gnu-ld --sysroot=/sysroot "$@"
