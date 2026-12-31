// A builtin for bash, which is a WebAssembly program: bash loads this and calls it.
#include <stdio.h>
#include <string.h>
typedef struct word_desc { char *word; int flags; } WORD_DESC; typedef struct word_list { struct word_list *next; WORD_DESC *word; } WORD_LIST;
struct builtin { char *name; int (*function)(WORD_LIST *); int flags; char *const *long_doc; const char *short_doc; char *handle; };
extern void *bind_variable(const char *, char *, int);
static int greet(WORD_LIST *l) { int n = 0; for (; l; l = l->next) printf("hello %s, from aarch64 in bash\n", l->word->word), n++; bind_variable("GREETED", n == 2 ? "two" : "?", 0); fflush(stdout); return n; }
static char *doc[] = {"Greets.", 0};
struct builtin greet_struct = {"greet", greet, 1, doc, "greet NAME...", 0};
