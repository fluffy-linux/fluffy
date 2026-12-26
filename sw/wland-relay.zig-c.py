# wland-relay.zig-c.py IN.c OUT.c: the C that Zig writes for arm64 Linux
# (-Dofmt=c), for wasm64, whose structures, constants and numbers of system
# calls are arm64's: the few instructions of arm64 in it, system calls and
# a barrier, become calls of zig_syscall (wland-relay.zig-c.c) and a
# barrier of the compiler's.  Any other instruction is an error.
import re
import sys

s = open(sys.argv[1]).read()


def call(m):
    args = re.findall(r"\((\w+)\)", m[3])
    return f"{m[1]} = zig_syscall({', '.join([m[2], *args] + ['0'] * (6 - len(args)))});"


s, calls = re.subn(r'__asm volatile\("svc #0": \[ret\]"=r"\((\w+)\): \[number\]"r"\((\w+)\)'
                   r'((?:, \[arg\d\]"r"\(\w+\))*): "memory"\);', call, s)
s = re.sub(r'\bregister\b(?=[^;=]*__asm\("x\d+"\))|\s*__asm\("x\d+"\)', "", s)
s = s.replace('__asm volatile("isb"::);', '__asm volatile(""::: "memory");')
left = re.findall(r'__asm volatile\("(?!")[^;]*;', s)
if left or not calls:
    sys.exit(f"wland-relay.zig-c.py: {calls} system calls; not translated: {left[:3]}")
s = s.replace('#include "zig.h"\n', '#include "zig.h"\nuintptr_t zig_syscall(' + ", ".join(["uintptr_t"] * 7) + ");\n", 1)
open(sys.argv[2], "w").write(s)
