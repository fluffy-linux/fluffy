# What gcc makes in the browser's world, tried (sw/gcc's CHECK; its output is
# compared with gcc.check.out).  $1: where gcc and gcc-libs are; the rest of
# the world is at /sw, as this runs in the machine.
s=$1 PATH=$1/gcc/bin:/sw/binutils/bin:/sw/coreutils/bin:/sw/bash/bin
flags="-B$s/gcc-libs/lib/ -L$s/gcc-libs/lib"
cxx="-nostdinc++ -isystem $s/gcc-libs/include/c++ -isystem $s/gcc-libs/include/c++/aarch64-unknown-linux-gnu"
export LD_LIBRARY_PATH=.:$s/gcc-libs/lib
try() { echo "\$ $*"; "$@" 2>&1; echo "= $?"; }
cc() { gcc $flags -O2 "$@" || echo "gcc $* failed"; }
c++() { g++ $flags $cxx -O2 "$@" || echo "g++ $* failed"; }

cc ../../../gcc.check-c.c -o c -lm
try ./c
cc -fPIC -shared ../../../gcc.check-lib.c -o libmine.so
cc ../../../gcc.check-use.c -o use -L. -lmine -lm
try ./use
try ./use dlopen
cc -fPIC -shared ../../../gcc.check-bash.c -o greet.so -Wl,--allow-shlib-undefined
enable -f ./greet.so greet
try greet you me
echo "GREETED=$GREETED"
cc ../../../gcc.check-sys.c -o sys
try ./sys
c++ -fPIC -shared ../../../gcc.check-xlib.cc -o libshape.so
c++ ../../../gcc.check-xmain.cc -o xmain -L. -lshape
try ./xmain
echo 'int main(void) { return no_such_function(); }' > typo.c
gcc $flags -w -std=gnu89 typo.c -o typo 2> err && echo "a typo linked"
[[ $(< err) == *"undefined reference to \`no_such_function'"* ]] || echo "a typo isn't named"
