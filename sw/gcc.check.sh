# What gcc makes in the browser's world, tried (sw/gcc's CHECK; its output is
# compared with gcc.check.out).  $1: where gcc's packages are; the rest of
# the world is at /sw, as this runs in the machine.
s=$1 PATH=$1/gcc-core/bin:$1/gcc-cxx/bin:/sw/binutils-core/bin:/sw/coreutils/bin:/sw/bash/bin
flags="-L$s/gcc-libs/lib"
cxx="-nostdinc++ -isystem $s/gcc-libs/include/c++ -isystem $s/gcc-libs/include/c++/aarch64-unknown-linux-gnu"
export LD_LIBRARY_PATH=.:$s/gcc-libs/lib
try() { echo "\$ $*"; "$@" 2>&1; echo "= $?"; }
cc() { gcc $flags -O2 "$@" || echo "gcc $* failed"; }
c++() { g++ $flags $cxx -O2 "$@" || echo "g++ $* failed"; }
# lacks NAME COMMAND...: COMMAND fails, and says that it is for NAME.
lacks() { ! "${@:2}" 2> err && [[ $(< err) == *"$1"* ]] || echo "${*:2}: not for lack of $1"; }

# C, and what is made of it, by the core alone.
mv $s/gcc-{cxx,lto,plugin} .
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
lacks cc1plus gcc -c ../../../gcc.check-xmain.cc
lacks lto-wrapper gcc $flags -flto ../../../gcc.check-c.c -o lto -lm
mv gcc-cxx $s/
c++ -fPIC -shared ../../../gcc.check-xlib.cc -o libshape.so
c++ ../../../gcc.check-xmain.cc -o xmain -L. -lshape
try ./xmain
# (A relocated one would give C++ the C headers of gcc before libstdc++'s.)
dirs=$(exec -a /sw/gcc-cxx/bin/g++ $s/gcc-cxx/bin/g++ -print-search-dirs)
[[ "$dirs" == *install:* && "$dirs" != */gcc-cxx/bin/* ]] || echo "g++ in its package takes itself for a relocated one"
[[ "$dirs" != *\** ]] || echo "g++ names a pattern among its directories"
mv gcc-lto $s/
cc -flto ../../../gcc.check-c.c -o lto -lm
test "$(./lto)" == "$(./c)" || echo "another program with -flto"
echo 'int main(void) { return no_such_function(); }' > typo.c
lacks "undefined reference to \`no_such_function'" gcc $flags -w -std=gnu89 typo.c -o typo
