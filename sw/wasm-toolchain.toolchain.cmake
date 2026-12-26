# CMake's toolchain file for Fluffy's WebAssembly world (CMAKE_TOOLCHAIN_FILE,
# which sw/wasm-build sets).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR wasm64)
set(CMAKE_C_COMPILER /sw/wasm-toolchain/bin/cc)
set(CMAKE_CXX_COMPILER /sw/wasm-toolchain/bin/c++)
set(CMAKE_ASM_COMPILER /sw/wasm-toolchain/bin/cc)
foreach(tool AR RANLIB NM STRIP OBJCOPY OBJDUMP READELF)
  string(TOLOWER ${tool} name)
  set(CMAKE_${tool} /sw/wasm-toolchain/bin/${name})
endforeach()

# Headers, libraries and packages are the world's; the programs that a build
# runs are x86_64's.
file(GLOB CMAKE_FIND_ROOT_PATH /sysroot/sw/*)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# CMake can change the run path only in a file that begins with ELF's magic,
# so a program gets the right one from the start.  (To run it before it is
# installed, with libraries that aren't either, LD_LIBRARY_PATH has to say
# where they are.)
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

# What a build or CTest wants to run, runs as it is (swbuild has the kernel
# start it): but CMake runs nothing for another machine unless it has a
# program for that, which env is.
set(CMAKE_CROSSCOMPILING_EMULATOR /sw/coreutils/bin/env)
