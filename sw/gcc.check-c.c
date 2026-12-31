// Calls of the world's libraries, and of its own functions, with every kind of argument.
#include <complex.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
static int mine(const char *f, ...) { va_list a, b; va_start(a, f); va_copy(b, a); int n = vprintf(f, a); char s[100]; vsnprintf(s, 100, f, b); va_end(a); va_end(b); return n == (int)strlen(s); }
static double add(int n, ...) { va_list a; va_start(a, n); double s = 0; while (n--) s += va_arg(a, int) + va_arg(a, double); va_end(a); return s; }
static int stat_cmp(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); } // private to this file
struct holder { int (*f)(const void *, const void *); }; __attribute__((noinline)) static void put(struct holder *h) { h->f = stat_cmp; } // its address stored at run time
struct pair { double a, b; }; struct one { double d; }; __attribute__((noinline)) struct pair swap(struct pair p, struct one o) { return (struct pair){p.b + o.d, p.a}; }
__attribute__((noinline)) long many(int a, double b, long c, float d, char e, short f, double g, int h, int i, double j, long k) { return a + b + c + d + e + f + g + h + i + j + k; }
int main(void)
{
	double v[] = {2.5, -1, 1e9, 0.25}; struct holder h; put(&h); qsort(v, 4, sizeof *v, h.f);
	printf("doubles sorted by a private function: %g %g %g %g\n", v[0], v[1], v[2], v[3]);
	printf("pow %.3f fmod %.3f hypotf %.3f ldexp %.1f atan2 %.4f\n", pow(2, 0.5), fmod(7.5, 2), hypotf(3, 4), ldexp(1.5, 4), atan2(1, 2));
	long double l = sqrtl(2.0L); printf("long double %.25Lf, powl %.3Lf, mixed %d %Lf %s\n", l, powl(2, 100), 7, 1.5L, "end");
	printf("many kinds: %d %ld %hhd %c %s %5.2f %-6s| %*d %e %%\n", -1, -2L, (char)-3, 'c', "str", 3.14159, "ab", 5, 42, 12345.678);
	div_t d = div(17, 5); ldiv_t ld = ldiv(-17, 5); printf("structures as results: %d %d, %ld %ld\n", d.quot, d.rem, ld.quot, ld.rem);
	double complex z = csqrt(-4 + 0 * I); printf("complex: %g %g, cabs %g\n", creal(z), cimag(z), cabs(3 + 4 * I));
	printf("my own variadics: %d ", mine("[%d %.1f %s %Lf] ", 1, 2.5, "x", 3.5L)); printf("%g\n", add(2, 1, 0.5, 2, 0.25));
	struct pair p = swap((struct pair){1, 2}, (struct one){10}); printf("my own structures: %g %g; eleven arguments: %ld\n", p.a, p.b, many(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11));
	char *e; double s = strtod("6.02e23xyz", &e); printf("strtod %g, rest %s; atof %g\n", s, e, atof("-0.5"));
	time_t t = 86400 * 365; struct tm *tm = gmtime(&t); char b[64]; strftime(b, 64, "%Y-%m-%d", tm); printf("time: %s, difftime %.0f\n", b, difftime(10, 3));
	volatile char c = -1; volatile wchar_t w = -1; printf("signs: %d %d\n", c < 0, w < 0);
	return 0;
}
