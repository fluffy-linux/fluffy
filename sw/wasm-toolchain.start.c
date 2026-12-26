/* start.c: starts a program of the world on the stand-in for the kernel, run.mjs.  Two names:
     wasm-run PROGRAM [ARG...]          more options for run.mjs may stand in RUN_OPTIONS
     wasm-binfmt PATH ARGV0 [ARG...]    so the kernel calls it for a program of the world (binfmt_misc, flag P: swbuild's sandbox_binfmt)
   Its /sw is /sysroot/sw where that has the file, or RUN_ROOT's.
   What the program is told about libraries (LD_LIBRARY_PATH ...) would send this PC's own programs, node first, to the world's libc.so.6.  So these variables have other names on the way,
   RUN_LD_..., which run.mjs takes back; and this program is a static one.  */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main (int argc, char **argv, char **env)
{
	int binfmt = strstr (argv[0], "binfmt") != NULL, n = 0, m = 0, root = 0; char here[4096], *s, *t; ssize_t l = readlink ("/proc/self/exe", here, sizeof here - 1);
	if (l < 0 || argc < 2 + binfmt) { fprintf (stderr, "usage: wasm-run PROGRAM [ARG...]\n"); return 2; } here[l] = 0; *strrchr (here, '/') = 0;
	while (env[n]) n++;
	char **e = calloc (n + 2, sizeof *e), **a = calloc (argc + 100, sizeof *a);
	for (int i = 0; i < n; i++) if (!strncmp (env[i], "LD_", 3)) asprintf (&e[i], "RUN_%s", env[i]); else { e[i] = env[i]; root |= !strncmp (env[i], "RUN_ROOT=", 9); }
	if (!root) e[n] = "RUN_ROOT=/sysroot";
	a[m++] = "node"; a[m++] = "--stack-size=7800"; asprintf (&a[m++], "%s/run.mjs", here); a[m++] = "--native"; a[m++] = "--all-env"; a[m++] = "--ticks=auto"; if (binfmt) asprintf (&a[m++], "--argv0=%s", argv[2]);
	for (s = strdup (getenv ("RUN_OPTIONS") ?: ""); (t = strtok (s, " ")) && m < 99; s = NULL) a[m++] = t;
	a[m++] = argv[1]; memcpy (a + m, argv + 2 + binfmt, (argc - 2 - binfmt) * sizeof *a);
	execve ("/sw/node/bin/node", a, e); perror ("/sw/node/bin/node"); return 127;
}
