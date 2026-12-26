/* wasm-machine.h: what a starter (wasm-machine.start.c), the host
   (wasm-machine.host.c) and the machine's first program (wasm-machine.init.c)
   tell each other.
   Numbers of signals and errors, and those flags of open() that go this way,
   are the same on both sides.  */
#include <stdint.h>

#define FILES 32		/* so many open files a program is given at most, */
#define NUMBERS 256		/* with numbers below this one */

/* A program to run.  Starter to host: with its open files (SCM_RIGHTS), in this
   order; host to machine: ID is set.  */
struct run {
	uint32_t size;		/* of all, the strings with it */
	uint32_t id;
	uint32_t uid, gid, umask;
	uint32_t arguments, variables, files;
	uint64_t ignored, blocked;	/* signals: 1 << (number - 1) */
	struct {
		int32_t number;	/* the program's */
		/* The earlier one that is the same open file, with one
		   position for both, or -1.  */
		int32_t same;
		int64_t position;	/* or -1: it has none */
		int32_t flags;	/* fcntl's */
		int32_t pad;
	} file[FILES];
	char strings[];		/* directory, path, arguments, environment; a zero byte behind each */
};

/* Host to machine: a signal for the program ID.  (Told from a program by its
   size.)  */
struct tell { uint32_t size, id, signal; };

/* Machine to host: the program ID has ended.  */
struct ended {
	uint32_t id;
	int32_t status;		/* as wait() has it */
	int64_t position[FILES];	/* its files' at the end, or -1 */
};

/* The machine finds a program's open file I as "/fd:ID:I".  */
#define FILE_NAME "fd:%u:%u"

#define PORT_FILES 564		/* the host's: 9P, */
#define PORT_CONTROL 1023	/* and the messages above */
