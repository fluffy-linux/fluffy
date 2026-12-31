// setjmp, threads, signals, processes.
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
static jmp_buf j; static sigjmp_buf sj; static __thread int mine = 5; static volatile int alarms;
static int leaves(const void *a, const void *b) { (void)a; (void)b; longjmp(j, 7); }
static void deep(int n) { if (n) deep(n - 1); else longjmp(j, 3); }
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER; static long sum; static int adds;
static void *work(void *p) { long n = (long)p; mine += n; for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&m); sum += n; pthread_mutex_unlock(&m); __atomic_fetch_add(&adds, 1, __ATOMIC_RELAXED); } char s[32]; snprintf(s, 32, "%.1f", n / 2.0); return (void *)(long)(mine * 100 + strlen(s)); }
static void on_alarm(int s) { (void)s; alarms++; }
static void on_info(int s, siginfo_t *i, void *c) { (void)c; printf("signal %d from %s, value %d\n", s, i->si_pid == getpid() ? "myself" : "?", i->si_value.sival_int); }
static void on_segv(int s) { (void)s; siglongjmp(sj, 1); }
static void at_end(void) { printf("atexit in %d\n", mine); }
int main(void)
{
	atexit(at_end); int r = setjmp(j); double keep = 1.5;
	if (!r) deep(5);
	if (r == 3) { int v[] = {2, 1}; qsort(v, 2, 4, leaves); }
	printf("setjmp: %d, out of qsort; %.1f\n", r, keep); fflush(stdout);
	pthread_t t[4]; long sums = 0; void *v; for (long i = 0; i < 4; i++) if (pthread_create(&t[i], 0, work, (void *)(i + 1))) perror("pthread_create"); for (int i = 0; i < 4; i++) pthread_join(t[i], &v), sums += (long)v;
	printf("threads: %ld (200000), %d (80000), %ld (3012), mine is still %d\n", sum, adds, sums, mine);
	struct sigaction a = {.sa_handler = on_alarm}; sigaction(SIGALRM, &a, 0); struct itimerval it = {{0, 5000}, {0, 5000}}; setitimer(ITIMER_REAL, &it, 0);
	volatile double x = 0; long rounds = 0; while (alarms < 5) x += 0.5, rounds++; it = (struct itimerval){0}; setitimer(ITIMER_REAL, &it, 0); printf("alarms while computing: %s, x is %s\n", alarms >= 5 ? "yes" : "no", x == rounds * 0.5 ? "right" : "WRONG");
	a = (struct sigaction){.sa_sigaction = on_info, .sa_flags = SA_SIGINFO}; sigaction(SIGUSR1, &a, 0); sigqueue(getpid(), SIGUSR1, (union sigval){.sival_int = 42});
	a = (struct sigaction){.sa_handler = on_segv}; sigaction(SIGSEGV, &a, 0); if (!sigsetjmp(sj, 1)) { *(volatile int *)8 = 1; puts("NOT REACHED"); } else puts("caught a null pointer, and went on");
	fflush(stdout); pid_t p = fork(); if (!p) { mine = 77; char *argv[] = {"sh", "-c", "exit 9", 0}; pid_t q = fork(); if (!q) { execv("/sw/bash/bin/bash", argv); _exit(1); } int st; waitpid(q, &st, 0); _exit(WEXITSTATUS(st) + (mine == 77)); }
	int st; waitpid(p, &st, 0); printf("fork: the child gave %d (10), mine is %d\n", WEXITSTATUS(st), mine);
	FILE *f = popen("echo piped", "r"); char s[32] = ""; if (fgets(s, 32, f)) s[strcspn(s, "\n")] = 0; pclose(f); printf("popen: %s, errno of a bad close: %s\n", s, close(99) ? strerror(errno) : "none");
	return 0;
}
