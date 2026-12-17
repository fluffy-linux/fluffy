/*
 * swmount: sw/swmount.c's reading of /etc/sw/fstab, read_table, which
 * runs as PID 1 at boot: a crash there stops the boot.  swmount.c is
 * included whole, its main renamed, and only read_table called (then
 * the lines it kept walked, as mount_tree walks them); nothing of it
 * that mounts, attaches a loop device, clones a tree, halts or execs
 * runs.  The input is the fstab, given by its memfd's name.
 */
#define main swmount_main
#include "../sw/swmount.c"
#undef main
#include "harness.h"

int main(void)
{
    while (__AFL_LOOP(10000)) {
        struct table t;
        if (read_table(file_of(0, __AFL_FUZZ_TESTCASE_BUF, __AFL_FUZZ_TESTCASE_LEN), &t) == 0) {
            for (int i = 0; i < t.n; i++) {
                if (!t.lines[i].dir || !t.lines[i].image)
                    abort();
                free(t.lines[i].dir);
                free(t.lines[i].image);
            }
            free(t.lines);
        }
    }
    return 0;
}
