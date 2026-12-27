/* wasm-machine.h: what a starter (wasm-machine.start.c), the host
   (wasm-machine.host.c) and the machine's first program (wasm-machine.init.c)
   tell each other.
   Numbers of signals and errors, and those flags of open() that go this way,
   are the same on both sides.  */
#include <stdint.h>

#define FILES 32		/* so many open files a program is given at most, */
#define NUMBERS 256		/* with numbers below this one */

/* A program to run.  Starter to host: with its open files (SCM_RIGHTS), in this
   order; host to machine: ID is set.  And the other way, a program of this PC
   that one of the world's starts: from the machine to the host.  */
struct run {
	uint32_t size;		/* of all, the strings with it */
	uint32_t id;
	uint32_t pid;		/* the starter's, and so the program's */
	uint32_t uid, gid, umask;
	uint32_t arguments, variables, files, zero;
	uint64_t ignored, blocked;	/* signals: 1 << (number - 1) */
	struct {
		int32_t number;	/* the program's */
		/* The earlier one that is the same open file, with one
		   position for both, or -1.  */
		int32_t same;
		int64_t position;	/* or -1: it has none */
		int32_t flags;	/* fcntl's */
		/* To the host: its starter has it, too, by the same number, so
		   the program may have it only by the way.  */
		uint32_t kept;
		/* To the host: what the machine knows the sandbox's file by; or
		   CARRIED: the machine alone has it, a pipe perhaps, and its
		   bytes go to and fro in frames.  */
		uint64_t which;
	} file[FILES];
	char strings[];		/* directory, path, arguments, environment; a zero byte behind each */
};
#define CARRIED UINT64_MAX

/* A frame, on the connection of a program of this PC's.  A carried file I has
   two streams: 2 I, what the program reads there, and 2 I + 1, what it writes.
     DATA: SIZE bytes of stream I follow, at most WINDOW.
     TAKEN: they are in their place, and the next may come; from the host also
        first of all, when somebody there waits for stream I.
     OVER: nothing more comes on stream I, or nobody takes more.
     SIGNAL: number I, for the program; from the host: for the one that started
        it, from a program that says kill $PPID.
     ENDED: the program has, and what it wrote has come; a struct ended
        follows.  */
struct frame { uint32_t what, i, size; };
enum { DATA = 1, TAKEN, OVER, SIGNAL, ENDED };
#define WINDOW 65536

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
#define PORT_CONTROL 1023	/* the messages above, */
#define PORT_BACK 1024		/* and a connection for each program of this PC's */
