// A shared library.
#include <stdio.h>
#include <stdlib.h>
static __thread int calls = 100; int shared_value = 11; double (*hook)(double);
__attribute__((constructor)) static void up(void) { printf("[library up]\n"); }
__attribute__((destructor)) static void down(void) { printf("[library down]\n"); }
int lib_next(void) { return ++calls; }
double lib_apply(double (*f)(double), double x) { return f(x) + (hook ? hook(x) : 0); }
void *lib_self(void) { return (void *)lib_next; }
