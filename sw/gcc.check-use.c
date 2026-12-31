// A program that uses it: linked with it, or (with an argument) by dlopen.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
extern int shared_value; extern double (*hook)(double); int lib_next(void); double lib_apply(double (*)(double), double); void *lib_self(void);
static double twice(double x) { return 2 * x; }
int main(int argc, char **argv)
{
	(void)argv; if (argc > 1) { // by dlopen
		void *h = dlopen("./libmine.so", RTLD_NOW); if (!h) { puts(dlerror()); return 1; }
		int (*next)(void) = (int (*)(void))dlsym(h, "lib_next"); void *(*self)(void) = (void *(*)(void))dlsym(h, "lib_self"); Dl_info i; dladdr((void *)next, &i);
		printf("dlopen: %d %d, one address: %d, dladdr %s\n", next(), next(), self() == (void *)next, i.dli_sname); dlclose(h);
		void *z = dlopen("libz.so.1", RTLD_NOW); printf("a WebAssembly library by dlopen: %s\n", *((const char *(*)(void))dlsym(z, "zlibVersion"))() ? "zlib" : "?"); return 0;
	}
	hook = twice; shared_value++; printf("linked: %d, %.2f, %d, one address: %d\n", lib_next(), lib_apply(sqrt, 16), shared_value, lib_self() == (void *)lib_next); return 0;
}
