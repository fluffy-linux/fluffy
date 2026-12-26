// machine.mjs: the smallest stand-in for Linux that can fork, exec, wait, pipe, send signals, start threads and save: many programs of the WebAssembly world, all in
// one thread of the engine.
// Nothing here suspends a WebAssembly stack.  Whenever a program has to wait or is to be copied, its system call is answered with SAVE: the program puts its
// stack into its memory and returns to us, "at rest".  Later __resume (stack pointer) goes on where it was, in the same instance or in a new one on a copy
// of the memory, and asks for the result with restart_syscall.  Used under Node (run.mjs) and in a browser's worker.
// A program can be one file, or several: itself, ld.so and shared libraries, as sw/wasm64-ld makes them.
export const SAVE = -(1n << 63n);
export const E = { TOOBIG: -7n, PERM: -1n, NOENT: -2n, SRCH: -3n, INTR: -4n, NOEXEC: -8n, BADF: -9n, CHILD: -10n, AGAIN: -11n, FAULT: -14n, INVAL: -22n, NOTTY: -25n, SPIPE: -29n, PIPE: -32n, NXIO: -6n, NOTDIR: -20n, RANGE: -34n, NOSYS: -38n, TIMEDOUT: -110n };
export const BLOCK = Symbol("it would wait");
const LOADING = new Set([56, 57, 67, 1000]);	// what ld.so does; see `again`
const POLL = 1 << 31, WORD = 16;	// SAVE as a poll's answer; the word that programs prepared with --ticks look at before they poll
const PAGE = 65536, CLONE_VM = 0x100n, CLONE_VFORK = 0x4000n, CLONE_THREAD = 0x10000n, CLONE_PARENT_SETTID = 0x100000n, CLONE_CHILD_CLEARTID = 0x200000n, CLONE_CHILD_SETTID = 0x1000000n, WNOHANG = 1n, CLOEXEC = 0o2000000n, SIGCHLD = 17;
// A program ends in the middle of its stack.  An exception of JavaScript's would stop at its first catch_all (a C++ destructor's); a trap doesn't.
const wrap = new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 127, 2, 5, 1, 0, 0, 0, 0, 7, 5, 1, 1, 102, 0, 0]));	// a table takes no function of JavaScript's; this makes one of them WebAssembly's
const { trap } = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 3, 2, 1, 0, 7, 8, 1, 4, 116, 114, 97, 112, 0, 0, 10, 5, 1, 3, 0, 0, 11]))).exports;

/** What the kernel has to know about a module before the engine sees it: the memory that it imports (pages at first and at most, whether it is shared), and where its last section
    begins and what is in it, if that is "resume": nobody needs it at a start, so the engine doesn't get to see it. */
function survey(b) {
	let p = 8, memory; const leb = () => { let r = 0, s = 0, x; do { x = b[p++]; r += (x & 127) * 2 ** s; s += 7; } while (x & 128); return r; };
	while (p < b.length) {
		const from = p, id = b[p++], end = leb() + p;
		if (id === 0 && end === b.length) { const l = leb(); if (new TextDecoder().decode(b.slice(p, p + l)) === "resume") return { memory, first: b.subarray(0, from), second: b.subarray(p + l) }; }
		if (id === 2) for (let n = leb(); n--;) {
			for (let k = 0; k < 2; k++) { const l = leb(); p += l; }
			const kind = b[p++];
			if (kind === 0) leb();
			else if (kind === 2) { const f = b[p++], min = leb(); memory = [min, f & 1 ? leb() : undefined, !!(f & 2)]; }
			else if (kind === 1) { p++; const f = b[p++]; leb(); if (f & 1) leb(); }
			else if (kind === 3) p += 2;
			else { p++; leb(); }
		}
		p = end;
	}
	if (!memory) throw new Error("it imports no memory"); return { memory, first: b, second: null };
}

const ELF_AT = 24, FUNCTIONS = 2 ** 32;	// a shared file has an ELF file from this byte on; there an address from 4 GiB on is a function: its place in the file's part of the table
const up = (x, to) => Math.ceil(x / to) * to;

/** Calls a function from the table.  All that the kernel calls have one type: sixteen numbers of 64 bits. */
const call = (f, ...a) => f(...a, ...Array(f.length - a.length).fill(0n));

/** A program's file, or a shared library's, compiled once for all processes. */
export class Program {
	constructor(name, bytes) {
		const { memory, first, second } = survey(bytes); this.name = name; [this.initial, this.maximum, this.shared] = memory; this.module = new WebAssembly.Module(first); this.second = second; this.prepared = !!second;
		const v = new DataView(bytes.buffer, bytes.byteOffset + ELF_AT), word = (at) => Number(v.getBigUint64(at, true)); if (v.byteLength < 64 || v.getUint32(0, true) !== 0x464c457f) return;
		// One of several files: what the kernel needs of its ELF half, the program headers.
		const count = v.getUint16(56, true), all = Array.from({ length: count }, (_, i) => 64 + i * 56).map((at) => ({ type: v.getUint32(at, true), offset: ELF_AT + word(at + 8), vaddr: word(at + 16), filesz: word(at + 32), memsz: word(at + 40), align: word(at + 48) }));
		const loads = all.filter((h) => h.type === 1 && h.vaddr < FUNCTIONS), last = loads.at(-1), interp = all.find((h) => h.type === 3);
		this.elf = { count, bytes, loads, entry: word(24) - FUNCTIONS, functions: all.find((h) => h.type === 1 && h.vaddr >= FUNCTIONS)?.memsz ?? 0, size: last.vaddr + last.memsz, align: Math.max(16, ...loads.map((h) => h.align)),
			stack: all.find((h) => h.type === 0x6474e551)?.memsz || 8 << 20, interpreter: interp && new TextDecoder().decode(bytes.slice(interp.offset, interp.offset + interp.filesz - 1)) };
	}
	/** The module with the resume functions, compiled when a process of this program goes on after a save for the first time. */
	get resume() {
		const module = new WebAssembly.Module(this.second); Object.defineProperty(this, "resume", { value: module }); return module;
	}
	memory(pages) { return new WebAssembly.Memory({ initial: pages ?? this.initial, maximum: this.maximum ?? 65536, shared: this.shared }); }
}

export class Machine {
	/**
	 * host: { read (fd, u8) -> count, write (fd, u8) -> count, now () -> ns, random (u8), sleep (until ns), file (path) -> bytes or null,
	 *         trace (text) or null; not needed: cwd, a path; files (machine, process, call) -> its answer or undefined, reopen (f), native (path), script (path): all from files.mjs,
	 *         clock (memory): not needed; from now on another thread sets the word at WORD in this memory again and again }
	 * first: who runs first after a fork, "child" or "parent"
	 * save: when a program is saved: "fork" (at forks only: while a program waits, the others run on top of its stack), "wait" (also when it waits),
	 *       or a function (system call's number, how many there were) -> whether this one is to be saved too
	 * move: whether a saved program goes on in a new instance on a copy of its memory
	 * again: fork works for a program that isn't prepared as well, if it does nothing but calculate, write and wait: the child starts again at the beginning, and its
	 *        system calls get the results that the parent's got, up to the fork.  This is what the tool's work is compared with (random.sh)
	 * polls: a function (how many polls there were) -> whether this one is answered with SAVE.  Programs have polls from the linker (park/tick.rs)
	 * fuel: how much a program may compute between two polls
	 * renew: after so many ms of computing, and again after twice, four times as many, a program's stack is taken down and built again; see old()
	 * stop: a function that is asked each time that a program has come to rest; true ends run() there: store() takes the machine, load() goes on with it elsewhere
	 */
	constructor(host, { first = "parent", save = "wait", move = false, again = false, stop = null, polls = null, fuel = 32768, renew = 0 } = {}) {
		Object.assign(this, { host, first, save, move, again, stop, polls, fuel, renew, renewed: 0, polled: 0, procs: new Map(), next: 100, calls: 0, saved: 0, forks: 0, spawns: 0, deep: 0, within: 0, times: null, programs: new Map() });
	}

	/** A process that starts at _start, as Linux's exec leaves it. */
	start(program, argv, env = []) {
		const p = this.process(program, null); [0, 1, 2].forEach((fd) => this.put(p, { host: fd }, fd));
		this.begin(p, argv, env); p.log = []; p.done = 0; p.given = [argv, env];
		return p;
	}
	/** part: the state of its stack: { sp, call or ret, inner: the same for a signal's handler that runs on top of it }.
	    files: of a program of several files: [file, where its data are, where its functions are in the table]; more of them come with dlopen.
	    A thread is a process that has its files, handlers and children in common with its `leader`, the process's first thread. */
	process(program, parent) {
		const p = { pid: this.next++, ppid: parent?.leader.pid ?? 1, program, fds: [], cloexec: new Set(parent?.cloexec), files: [...parent?.files ?? []], memory: null, exports: null, at: "start", entry: "_start", part: { sp: 0n, ret: 0n }, leaving: null,
			children: new Set(), status: null, handlers: new Map(parent?.handlers), pending: [], blocked: parent?.blocked ?? 0n, clear: 0n };
		p.leader = p; p.group = parent?.leader.group ?? p.pid; p.cwd = parent?.leader.cwd ?? this.host.cwd ?? "/"; p.mask = parent?.leader.mask ?? 0o22; this.procs.set(p.pid, p); parent?.children.add(p.pid); parent?.fds.forEach((f, i) => f && this.put(p, f, i, p.cloexec.has(i)));
		return p;
	}
	threads(p) { return [...this.procs.values()].filter((q) => q.leader === p.leader && q.at !== "left"); }
	/** The process's instances on this memory, in which nothing changes.  A program that is one file has its globals and its table itself; for one of several they are made here. */
	instance(p, memory) {
		p.memory = memory; p.parts = []; if (this.host.clock) this.host.clock(memory); else if (this.polls) set32(memory, WORD, 1);
		if (p.program.elf) {
			const word = (value) => new WebAssembly.Global({ value, mutable: true }, value === "i64" ? 0n : 0);
			Object.assign(p, { sp: word("i64"), tp: word("i64"), frame: word("i32"), leaves: word("i32"), table: new WebAssembly.Table({ element: "anyfunc", initial: 1 }), resumes: null, places: 0 });
			p.tags = { __cpp_exception: new WebAssembly.Tag({ parameters: ["i64"] }), __c_longjmp: new WebAssembly.Tag({ parameters: ["i64"] }) };	// an exception crosses files only if they have the same tag
			for (const f of p.files) this.part(p, ...f);
		} else {
			const x = new WebAssembly.Instance(p.program.module, { env: { memory }, linux: this.linux(p), math: Math }).exports; p.parts.push({ file: p.program, exports: x, base: 0, places: Infinity });
			p.exports = x; p.sp = x.__stack_pointer; p.frame = x["resume.frame"]; p.leaves = x["resume.leaving"];
			this.slot(p, x);
			p.program.top ??= Number(p.sp.value);	// where the first stack begins; the data lie above it
		}
	}
	/** Can it leave its stack?  Only if all its files can. */
	prepared(p) { return p.parts.every((f) => f.file.prepared); }
	linux(p) { return { syscall: (nr, a, b, c, d, e, f) => this.syscall(p, Number(nr), [a, b, c, d, e, f]), poll() {} }; }
	/** One more instance of a program of several files: it puts its functions into the process's table.  The same files in the same order get the same places in the table that leads to the resume functions, and so the same numbers for their sites. */
	part(p, file, memory, table) {
		const more = table + file.elf.functions - p.table.length, constant = (value, v) => new WebAssembly.Global({ value }, v), base = p.places; if (more > 0) p.table.grow(more);
		const env = { memory: p.memory, __indirect_function_table: p.table, __stack_pointer: p.sp, __thread_pointer: p.tp, __memory_base: constant("i64", BigInt(memory)), __table_base: constant("i64", BigInt(table)), __table_base32: constant("i32", table), ...p.tags,
			__frame: p.frame, __leaving: p.leaves, __resume_base: constant("i32", base) };
		const x = new WebAssembly.Instance(file.module, { linux: this.linux(p), env, math: Math }).exports, places = x["resume.places"]?.value ?? 0; p.places += places; p.parts.push({ file, exports: x, base, places, env }); this.slot(p, x);
	}
	/** Through this slot a file polls, if it does. */
	slot(p, x) { x["kw_prog:refuel"]?.set(0, p.asks ??= new WebAssembly.Instance(wrap, { "": { "": () => this.poll(p) } }).exports.f); }
	/** Goes on with the frames at SP.  First the resume functions of those files are made ready that have a frame there: each begins with its site's number and its size.
	    The number's upper half is a place in the table that leads to the resume functions; the first number of a file's first place is that of the innermost frame, saved in a system call,
	    and the first of its second place, saved in a poll. */
	resume(p, sp) {
		const view = new DataView(p.memory.buffer); let outermost; if (p.program.elf) { p.resumes ??= new WebAssembly.Table({ element: "anyfunc", initial: 0 }); p.resumes.grow(p.places - p.resumes.length); }
		for (let at = Number(sp); ; at += view.getUint32(at + 4, true)) {
			const number = view.getUint32(at, true), n = number >>> 16, f = p.parts.find((f) => n >= f.base && n < f.base + f.places);
			f.resume ??= new WebAssembly.Instance(f.file.resume, { env: { memory: p.memory, __resume_table: p.resumes, ...f.env }, program: f.exports }).exports.__resume; outermost ??= f.resume;
			if (p.parts.length === 1 || (number & 65535) === 0 && n < f.base + 2) break;
		}
		outermost(sp);
	}
	/** Where the kernel enters a program: at an export.  A program of several files has none for it, but it has told the number of the function in its table: the ELF file's entry, or the
	    first word on a new thread's stack.  (A handler's is sa_restorer: see signals().) */
	entry(p) {
		if (!p.program.elf) return p.entry === "_start" && p.exports["kw_prog:entry"] || p.exports[p.entry];
		return p.table.get(p.entry === "_start" ? p.first : Number(new DataView(p.memory.buffer).getBigInt64(Number(p.part.sp), true)));
	}
	/** What Linux's exec does: a new memory, in it the first stack block; for a program of several files also its data and ld.so's, which gets the rest itself. */
	begin(p, argv, env) {
		const f = p.program; let aux = []; p.files = [];
		if (f.elf) {
			// From below: the stack, the program, ld.so.
			const at = up(f.elf.stack, f.elf.align), end = at + f.elf.size, ld = f.elf.interpreter && this.program(f.elf.interpreter), ldAt = ld ? up(end, ld.elf.align) : 0, memory = f.memory(up(ld ? ldAt + ld.elf.size : end, PAGE) / PAGE); p.files.push([f, at, 1]); if (ld) p.files.push([ld, ldAt, 1 + f.elf.functions]); f.top = f.elf.stack;
			for (const [{ elf }, base] of p.files) for (const h of elf.loads) new Uint8Array(memory.buffer).set(elf.bytes.subarray(h.offset, h.offset + h.filesz), base + h.vaddr);
			this.instance(p, memory); p.sp.value = BigInt(f.top); p.first = 1 + (ld ? f.elf.functions + ld.elf.entry : f.elf.entry);
			aux = [3, at + 64, 4, 56, 5, f.elf.count, 7, ldAt, 9, 1 + f.elf.entry];
		} else this.instance(p, f.memory());
		p.entry = "_start"; this.block(p, argv, env, aux);
	}
	/** A file by its name; it is read and compiled once. */
	program(name, bytes) { if (!this.programs.has(name)) this.programs.set(name, new Program(name, bytes ?? this.host.file(name))); return this.programs.get(name); }
	/** The first stack block, from the top down: the strings, the auxiliary vector, the environment, the arguments and their count. */
	block(p, argv, env, aux) {
		const u8 = new Uint8Array(p.memory.buffer), view = new DataView(p.memory.buffer), enc = new TextEncoder();
		let sp = Number(p.sp.value);
		const push = (b) => { sp -= b.length; u8.set(b, sp); return BigInt(sp); }, text = (s) => push(enc.encode(s + "\0"));
		const random = new Uint8Array(16); this.host.random(random);
		const at = push(random), name = text(argv[0] ?? ""), e = env.map(text), a = argv.map(text);
		const words = [BigInt(a.length), ...a, 0n, ...e, 0n, 6n, BigInt(PAGE), 17n, 100n, 11n, 1000n, 12n, 1000n, 13n, 1000n, 14n, 1000n, 23n, 0n, 25n, at, 31n, name, ...aux.map(BigInt), 0n, 0n];
		sp = (sp - words.length * 8) & ~15;
		words.forEach((w, i) => view.setBigUint64(sp + i * 8, w, true));
		p.part = { sp: BigInt(sp) };
	}

	/** Runs until every process has ended (or, for a nested call, until `until` says so); false if stop ended it. */
	run(until = () => ![...this.procs.values()].some((p) => p.at !== "zombie")) {
		while (!until()) {
			let went = false; this.alarms();
			for (const p of [...this.procs.values()]) {
				if (p.at === "start" || p.at === "rest") { this.step(p); went = true; if (this.halted) return false; break; }
				if (p.at === "saved") { this.settle(p); went = true; break; }
				if (p.at === "wait") { const part = innermost(p), r = this.answer(p, part.call); if (r !== BLOCK) { if (p.at === "wait") { part.call = null; part.ret = r; p.at = "rest"; } went = true; break; } }	// (or one of this PC's programs has ended)
			}
			if (!went && !until()) {
				const wake = Math.min(...[...this.procs.values()].flatMap((p) => [(p.at === "wait" && innermost(p).call.until) || Infinity, (p.leader === p && p.at !== "zombie" && p.alarm) || Infinity]));
				if (wake === Infinity) throw new Error("everybody waits: " + [...this.procs.values()].map((p) => `${p.pid} ${p.at} ${p.part && innermost(p).call?.nr}`).join(", "));
				this.host.sleep(wake);
			}
		}
		return true;
	}
	/** One process runs until it ends or comes to rest. */
	step(p) {
		const first = p.at === "start"; p.at = "run"; p.now = p.part; p.sp.value = p.part.sp; if (p.tp) p.tp.value = p.part.tp ?? 0n; if (first) p.turn = this.renew; if (this.renew) p.since = performance.now();
		try {
			if (first) call(this.entry(p), p.part.sp); else this.resume(p, p.part.sp);
			if (!this.left(p)) throw new Error(`${p.program.name}: ${p.entry} returned`);
		} catch (e) {
			if (p.exec) { p.at = p.exec; p.exec = null; } else if (p.gone === "thread") this.leave(p); else if (p.gone) this.end(p, p.gone); else if (!this.crashed(p, e)) throw e;
			return;
		}
		// At rest: all of the program is in its memory, and its stack pointer says where.
		p.part = { ...p.leaving, sp: p.sp.value, tp: p.tp?.value }; p.leaving = null; p.at = "saved"; this.saved++;
		if (!this.within && this.stop?.(p)) this.halted = true; else this.settle(p);
	}
	/** The program has returned to us.  Because it leaves its stack?  Then the stack pointer is put where its frames begin. */
	left(p) { if (!p.leaves?.value) return false; p.leaves.value = 0; p.sp.value = BigInt(p.frame.value >>> 0); return true; }
	/** Answers the system call in which a program was saved, or leaves it waiting for the answer. */
	settle(p) {
		const part = innermost(p), c = part.call;
		if (c?.nr === 220) { part.call = null; this.fork(p, part, c.a); return; }
		if (this.move && (p.shares || this.threads(p).length > 1)) this.instance(p, p.memory);
		else if (this.move) { const old = p.memory, m = p.program.memory(old.buffer.byteLength / PAGE); this.instance(p, m); copy(old, m, lowest([p])); }
		const r = c ? this.answer(p, c) : part.ret;
		if (r === BLOCK) p.at = "wait"; else { part.call = null; part.ret = r; p.at = "rest"; }
	}
	/** The machine as data that structuredClone, IndexedDB and v8.serialize take, after `stop` has ended run(): every program is at rest.  Of a memory only what lies
	    above the stack pointer is worth keeping, and of that the pages with something in them. */
	store() {
		const all = [...this.procs.values()], kept = new Map([[null, null]]), copies = new Map();	// threads have one memory, and one record of files, in common: also in the copy
		for (const m of new Set(all.map((p) => p.memory))) if (m) kept.set(m, { size: m.buffer.byteLength, pieces: pieces(m, lowest(all.filter((p) => p.memory === m))) });
		const none = Object.fromEntries(["exports", "parts", "sp", "tp", "frame", "leaves", "table", "resumes", "tags", "asks"].map((k) => [k, null]));
		for (const p of all) copies.set(p, { ...p, ...none, program: p.program.name, files: p.files.map(([f, ...at]) => [f.name, ...at]), memory: kept.get(p.memory), how: p.how && { ...p.how, why: null } });
		for (const c of copies.values()) c.leader = copies.get(c.leader);
		return { next: this.next, procs: [...copies.values()] };
	}
	/** Goes on with such a machine: here, or in another process or tab, where the programs' files have the same names. */
	load({ next, procs }) {
		this.next = next; const made = new Map([[null, null]]);
		for (const f of new Set(procs.flatMap((p) => p.fds))) if (f?.path) this.host.reopen(f);
		for (const p of procs) {
			const m = p.memory; p.program = this.program(p.program); p.files = p.files.map(([f, ...at]) => [this.program(f), ...at]); if (p.program.elf) p.program.top = p.program.elf.stack; this.procs.set(p.pid, p);
			if (!made.has(m)) { made.set(m, p.program.memory(m.size / PAGE)); const u8 = new Uint8Array(made.get(m).buffer); for (const [at, bytes] of m.pieces) u8.set(bytes, at); }
			if (m) this.instance(p, made.get(m));
		}
	}
	crashed(p, e) {
		if (!(e instanceof WebAssembly.RuntimeError || e instanceof RangeError || e instanceof WebAssembly.Exception)) return false;
		this.host.trace?.(`${p.pid}: ${e.stack}`); this.end(p, { signal: /unreachable|signature|null function/.test(e.message) ? 4 : /zero/.test(e.message) ? 8 : 11, why: e });
		return true;
	}
	/** The parent is at rest.  The child gets a memory of the same size, an instance on it, and what lies above the stack pointer: see lowest(). */
	fork(p, part, [flags, , ptid, , ctid]) {
		this.host.wind?.();
		const c = this.process(p.program, p), t = this.times && performance.now();
		const m = p.program.memory(p.memory.buffer.byteLength / PAGE); this.instance(c, m);
		const u = this.times && performance.now(); copy(p.memory, m, lowest(this.threads(p)));
		if (this.times) { const now = performance.now(); this.times.copy += now - u; this.times.instance += u - t; }
		this.forks++; c.part = structuredClone(p.part); innermost(c).ret = 0n; part.ret = BigInt(c.pid); c.at = p.at = "rest";
		if (flags & CLONE_CHILD_SETTID) set32(m, ctid, c.pid);
		if (flags & CLONE_PARENT_SETTID) set32(p.memory, ptid, c.pid);
		const last = this.first === "parent" ? c : p; this.procs.delete(last.pid); this.procs.set(last.pid, last);
	}
	/** A thread: an instance of its own on the same memory, which starts at _clone on a stack of its own there.  Its number is cleared when it ends: pthread_join waits. */
	thread(p, [flags, sp, ptid, tp, ctid]) {
		this.host.wind?.();
		const c = this.process(p.program, null); Object.assign(c, { leader: p.leader, ppid: p.ppid, files: p.files, fds: p.fds, cloexec: p.cloexec, children: p.children, handlers: p.handlers, blocked: p.blocked, entry: "_clone", part: { sp, tp } });
		this.instance(c, p.memory); if (flags & CLONE_PARENT_SETTID) set32(p.memory, ptid, c.pid); if (flags & CLONE_CHILD_CLEARTID) c.clear = ctid;
		return BigInt(c.pid);
	}
	/** One thread ends, but not the last one. */
	leave(p) {
		if (p.clear) { set32(p.memory, p.clear, 0); this.wake(p, p.clear, 1); }
		if (p.leader === p) p.at = "left"; else this.procs.delete(p.pid);
	}
	wake(p, at, most) {
		let n = 0;
		for (const q of this.procs.values()) { const c = q.at === "wait" && q.memory === p.memory && innermost(q).call; if (c && c.nr === 98 && c.a[0] === at && !c.woken && n < most) { c.woken = true; n++; } }
		return BigInt(n);
	}
	/** posix_spawn's child: an instance of its own on the parent's memory, with a stack of its own there, which starts at _clone.  The parent waits in its system
	    call until the child has a program or has ended; so nothing of the parent has to be saved, and it needs no preparation. */
	spawn(p, [flags, sp]) {
		if (!(flags & CLONE_VFORK) || !sp) return E.INVAL;	// vfork itself: glibc's vfork is fork
		const c = this.process(p.program, p); this.spawns++;
		this.instance(c, p.memory); c.shares = true; c.entry = "_clone"; c.part = { sp, tp: p.tp?.value }; const tls = c.exports?.__tls_base;
		if (tls && p.memory.buffer instanceof SharedArrayBuffer) tls.value = p.exports.__tls_base.value;	// without CLONE_SETTLS it has its parent's thread-local data, as on every machine; a program without shared memory has them in one place
		const was = this.save; this.save = this.prepared(p) ? was : "fork"; this.within++; this.run(() => !c.shares); this.within--; this.save = was;
		return BigInt(c.pid);
	}
	/** The other fork: see `again`. */
	repeat(p) {
		const c = this.process(p.program, p); this.forks++; this.begin(c, ...p.given);
		c.log = [...p.log, { r: 0n }]; c.done = 0; c.given = p.given; return BigInt(c.pid);
	}
	exec(p, name, argv, env) {
		if (name[0] !== "/") name = `${p.leader.cwd}/${name}`; const known = this.programs.has(name), bytes = known ? null : this.host.file(name), script = !known && !bytes && this.host.script?.(name); if (script) return this.exec(p, script[0], [...script, name, ...argv.slice(1)], env);
		if ([...argv, ...env].reduce((n, s) => n + s.length + 9, 0) > 1 << 18) return E.TOOBIG; const other = known || bytes ? 0 : this.host.native?.(name) ?? -2; if (other < 0) return BigInt(other); if (bytes && (bytes[0] !== 0 || bytes[1] !== 97)) return E.NOEXEC;
		if (other) { for (const n of p.cloexec) this.drop(p, n); p.handlers.clear(); p.shares = false; p.memory = p.exports = null; p.parts = []; p.part = { call: { nr: other, a: [], name, argv, env } }; p.exec = "wait"; trap(); }
		p.program = this.program(name, bytes); for (const n of p.cloexec) this.drop(p, n);
		for (const [s, h] of p.handlers) if (h.handler > 1n) p.handlers.delete(s);
		this.begin(p, argv, env); p.shares = false; p.exec = "start"; trap();
	}
	end(p, how) {
		for (const q of this.threads(p)) if (q !== p.leader) this.procs.delete(q.pid);
		p = p.leader; p.fds.forEach((f, i) => f && this.drop(p, i));
		p.at = "zombie"; p.how = how; p.status = how.signal ?? (how.status & 255) << 8; p.exports = p.parts = p.memory = null; p.shares = false;
		for (const c of p.children) { const q = this.procs.get(c); if (q) q.ppid = 1; if (q?.at === "zombie") this.procs.delete(c); }
		const parent = this.procs.get(p.ppid); if (parent) this.send(parent, SIGCHLD, p.pid); else if (p.ppid !== 1) this.procs.delete(p.pid);
	}

	// Descriptors: a pipe counts its ends.
	put(p, f, n = -1, cloexec = false) { if (n < 0) { n = p.fds.findIndex((x) => !x); if (n < 0) n = p.fds.length; } if (p.fds[n]) this.drop(p, n); p.fds[n] = f; if (f.pipe) f.pipe[f.end]++; if (cloexec) p.cloexec.add(n); else p.cloexec.delete(n); return n; }
	drop(p, n) { const f = p.fds[n]; p.fds[n] = null; p.cloexec.delete(n); if (f.pipe) f.pipe[f.end]--; }

	// Signals.  A handler runs at the end of a system call, on top of the program's stack: _signal calls it.  If it is saved itself, the stack is in two parts: the
	// handler's, which came to rest first, and below it the program's, whose system call is then answered with SAVE as well.
	send(p, sig, from, code = 0) { const h = p.handlers.get(sig)?.handler ?? 0n; if (h === 1n || (h === 0n && sig === SIGCHLD)) return; p.pending.push({ sig, from, code }); }
	signals(p, part, r) {
		for (;;) {
			let inner = part.inner; part.inner = null; const sp = p.sp;
			if (!inner) {
				const i = p.pending.findIndex((s) => !(p.blocked >> BigInt(s.sig - 1) & 1n)); if (i < 0) return r;
				const [s] = p.pending.splice(i, 1), h = p.handlers.get(s.sig); if (!h) { p.gone = { signal: s.sig }; trap(); }
				inner = { old: sp.value, blocked: p.blocked, ret: 0n }; p.blocked |= h.mask | 1n << BigInt(s.sig - 1);
				const at = (inner.old - 1024n) & -16n, view = new DataView(p.memory.buffer); new Uint8Array(p.memory.buffer, Number(at), 1024).fill(0); view.setInt32(Number(at), s.sig, true); view.setInt32(Number(at) + 8, s.code, true); view.setInt32(Number(at) + 16, s.from, true);
				sp.value = at; p.now = inner; call(p.table.get(Number(h.restorer)), h.handler, h.flags & 4n, BigInt(s.sig), at, at + 128n);
			} else { p.now = inner; sp.value = inner.sp; this.resume(p, inner.sp); }
			p.now = part;
			if (this.left(p)) { part.inner = { ...p.leaving, sp: sp.value, old: inner.old, blocked: inner.blocked }; part.ret = r; p.leaving = { inner: part.inner, ret: r, old: part.old, blocked: part.blocked }; return SAVE; }
			sp.value = inner.old; p.blocked = inner.blocked;
		}
	}

	syscall(p, nr, a) {
		const n = nr === 128 ? this.calls : this.calls++, part = p.now;
		if (nr === 93 || nr === 94) { p.gone = nr === 93 && this.threads(p).length > 1 ? "thread" : { status: Number(a[0]) }; trap(); }
		const known = this.again && nr !== 128 && p.done < p.log.length ? p.log[p.done++] : null;	// one of the parent's calls before the fork
		let r; const c = { nr, a }, save = () => { p.leaving = { call: c, old: part.old, blocked: part.blocked }; return SAVE; };
		if (nr === 128) r = part.ret;	// restart_syscall: the stack is there again; now the call that was answered with SAVE has its result
		else if (known && !LOADING.has(nr)) { if (known.at) new DataView(p.memory.buffer).setInt32(Number(known.at), known.status, true); return known.r; }
		else if (nr === 220 && !(a[0] & CLONE_VM)) { if (this.prepared(p)) return save(); r = this.again ? this.repeat(p) : E.NOSYS; }
		else if (nr === 221) { const text = (at) => cstring(p, at), list = (at) => { const l = [], v = new DataView(p.memory.buffer); for (let i = Number(at); at && v.getBigInt64(i, true); i += 8) l.push(text(v.getBigInt64(i, true))); return l; }; r = this.exec(p, text(a[0]), list(a[1]), list(a[2])); }
		else if (nr !== 220 && this.prepared(p) && (typeof this.save === "function" && this.save(nr, n) || this.old(p))) r = save();
		else if ((r = nr !== 220 ? this.answer(p, c) : a[0] & CLONE_THREAD ? this.thread(p, a) : this.spawn(p, a)) === BLOCK) {
			if (this.save !== "fork" && this.prepared(p)) r = save();
			else { this.deep++; this.within++; this.run(() => (r = this.answer(p, c)) !== BLOCK); this.within--; }	// the others run on top of its stack
		}
		if (this.again && !known) { const at = nr === 260 && r > 0n && a[1]; p.log.push({ r, at, status: at && new DataView(p.memory.buffer).getInt32(Number(at), true) }); p.done++; }
		if (p.leader.alarm) this.alarms(); if (r !== SAVE && (part.inner || p.pending.length)) r = this.signals(p, part, r); if (p.unmask !== undefined && r !== SAVE) { p.blocked = p.unmask; p.unmask = undefined; }
		this.host.trace?.(`${p.pid}: ${nr} (${a.map((x) => x > -4096n && x < 4096n ? x : "0x" + BigInt.asUintN(64, x).toString(16)).join(", ")}) = ${r === SAVE ? "save" : r}`);
		return r;
	}
	/** An engine compiles a function with care when it has been busy for a while; but who is in it already stays in the old code, for hours if it is a program's main loop.  Building the
	    stack again brings the program into the new code. */
	old(p) { if (!this.renew || performance.now() - p.since < p.turn) return false; p.turn *= 2; this.renewed++; return true; }
	/** A program that has computed for a while: its next fuel, or SAVE.  When it goes on after that, it polls once more, and then it gets some.  Here too a signal's
	    handler can run.  It must leave 128 bytes below the stack pointer alone: a function that calls nobody keeps things there (clang's red zone). */
	poll(p) {
		const part = p.now; if (p.leader.alarm) this.alarms(); if (this.host.clock) set32(p.memory, WORD, 0);
		if (part.polled) part.polled = false;
		else if (this.polled++, this.prepared(p) && (this.polls?.(this.polled) || this.old(p))) {
			p.leaving = { ret: 0n, old: part.old, blocked: part.blocked, polled: true }; this.procs.delete(p.pid); this.procs.set(p.pid, p);	// it is the others' turn
			return POLL;
		}
		if ((part.inner || p.pending.length) && this.signals(p, part, 0n) === SAVE) { p.leaving.polled = true; return POLL; }
		return this.fuel;
	}
	/** Who has set an alarm, and it is time: the signal. */
	alarms() { for (const p of this.procs.values()) if (p.alarm && p.leader === p && p.at !== "zombie" && Number(this.host.now()) >= p.alarm) { p.alarm = p.every ? p.alarm + p.every : 0; this.send(p, 14, 0, 128); } }
	/** One system call: its result, or BLOCK. */
	answer(p, c) {
		const known = this.host.files?.(this, p, c); if (known !== undefined) return known;
		const [a, b, d, e] = c.a, u8 = (at, n) => new Uint8Array(p.memory.buffer, Number(at), Number(n)), view = () => new DataView(p.memory.buffer), fd = (n) => p.fds[Number(n)];
		switch (c.nr) {
		case 17: { const s = new TextEncoder().encode(p.leader.cwd + "\0"); if (s.length > b) return E.RANGE; u8(a, s.length).set(s); return BigInt(s.length); }	// getcwd
		case 23: { const f = fd(a); if (!f) return E.BADF; let n = 0; while (p.fds[n]) n++; return BigInt(this.put(p, f, n, false)); }	// dup
		case 24: { const f = fd(a); if (!f) return E.BADF; return BigInt(this.put(p, f, Number(b), !!(d & CLOEXEC))); }	// dup3
		case 25: { // fcntl
			const f = fd(a); if (!f) return E.BADF;	// (the third argument is an int, read by glibc as a pointer: what is in its upper half is chance)
			switch (Number(b)) { case 0: case 1030: { let n = Number(BigInt.asIntN(32, d)); while (p.fds[n]) n++; return BigInt(this.put(p, f, n, b !== 0n)); } case 1: return p.cloexec.has(Number(a)) ? 1n : 0n; case 2: if (d & 1n) p.cloexec.add(Number(a)); else p.cloexec.delete(Number(a)); return 0n; case 3: return 2n; default: return 0n; }
		}
		case 29: return E.NOTTY;
		case 57: if (!fd(a)) return E.BADF; this.drop(p, Number(a)); return 0n;
		case 59: { const pipe = { r: 0, w: 0, data: [] }, x = !!(b & CLOEXEC); view().setInt32(Number(a), this.put(p, { pipe, end: "r" }, -1, x), true); view().setInt32(Number(a) + 4, this.put(p, { pipe, end: "w" }, -1, x), true); return 0n; }
		case 63: { // read
			const f = fd(a); if (!f || f.end === "w") return E.BADF;
			if (!f.pipe) return BigInt(this.host.read(f.host, u8(b, d)));
			if (!f.pipe.data.length) return f.pipe.w ? BLOCK : 0n;
			const n = Math.min(Number(d), f.pipe.data.length); u8(b, n).set(f.pipe.data.splice(0, n)); return BigInt(n);
		}
		case 64: { // write
			const f = fd(a); if (!f || f.end === "r") return E.BADF;
			if (!f.pipe) return BigInt(this.host.write(f.host, u8(b, d)));
			if (!f.pipe.r) { this.send(p, 13, p.pid); return E.PIPE; }
			if (f.pipe.data.length + Number(d) > 65536) return BLOCK;
			f.pipe.data.push(...u8(b, d)); return d;
		}
		case 66: { let n = 0n; for (let i = 0; i < Number(d); i++) { const at = view().getBigInt64(Number(b) + i * 16, true), l = view().getBigInt64(Number(b) + i * 16 + 8, true); if (!l) continue; const r = this.answer(p, { nr: 64, a: [a, at, l] }); if (r === BLOCK || r < 0n) return n || r; n += r; } return n; }
		case 80: { const f = fd(a); if (!f) return E.BADF; putStat(p, b, { mode: f.pipe ? 0o10600 : 0o20600 }); return 0n; }	// fstat
		case 96: p.clear = a; return BigInt(p.pid);
		case 172: return BigInt(p.leader.pid);
		case 178: return BigInt(p.pid);
		case 98: { // futex: wait, wake, wait_bitset, wake_bitset; the time limit is relative for the first
			const op = Number(b & 127n); if (op === 1 || op === 10) return this.wake(p, a, Number(d)); if (op !== 0 && op !== 9) return E.NOSYS;
			if (!c.waits) { if (view().getInt32(Number(a), true) !== Number(BigInt.asIntN(32, d))) return E.AGAIN; c.waits = true; if (e) c.until = Number(view().getBigInt64(Number(e), true)) * 1e9 + Number(view().getBigInt64(Number(e) + 8, true)) + (op ? 0 : Number(this.host.now())); }
			return c.woken ? 0n : Number(this.host.now()) >= c.until ? E.TIMEDOUT : interrupted(p) ? E.INTR : BLOCK;
		}
		case 99: case 135: { if (c.nr === 135) { const old = p.blocked; if (b) { const m = view().getBigInt64(Number(b), true); p.blocked = a === 0n ? old | m : a === 1n ? old & ~m : m; } if (d) view().setBigInt64(Number(d), old, true); } return 0n; }
		case 101: case 115: { // nanosleep, clock_nanosleep
			const at = Number(c.nr === 101 ? a : d); c.until ??= Number(this.host.now()) + Number(view().getBigInt64(at, true)) * 1e9 + Number(view().getBigInt64(at + 8, true));
			return Number(this.host.now()) >= c.until ? 0n : interrupted(p) ? E.INTR : BLOCK;
		}
		case 113: { const t = this.host.now(); view().setBigInt64(Number(b), t / 1000000000n, true); view().setBigInt64(Number(b) + 8, t % 1000000000n, true); return 0n; }
		case 124: return 0n;	// sched_yield
		case 129: case 130: case 131: { const q = this.procs.get(Number(c.nr === 131 ? b : a)), sig = Number(c.nr === 131 ? d : b); if (!q) return E.SRCH; if (sig) this.send(q, sig, p.pid, c.nr === 129 ? 0 : -6); return 0n; }	// kill, tkill, tgkill
		case 134: { // rt_sigaction
			const old = p.handlers.get(Number(a)); if (d) { [old?.handler, old?.flags, old?.restorer, old?.mask].forEach((x, i) => view().setBigInt64(Number(d) + i * 8, x ?? 0n, true)); }
			if (b) { const [handler, flags, restorer, mask] = [0, 1, 2, 3].map((i) => view().getBigInt64(Number(b) + i * 8, true)); if (handler) p.handlers.set(Number(a), { handler, flags, restorer, mask }); else p.handlers.delete(Number(a)); }
			return 0n;
		}
		case 102: case 103: { // getitimer, setitimer: the real one only
			if (a !== 0n) return 0n; const q = p.leader, now = Number(this.host.now()), left = q.alarm ? Math.max(1000, q.alarm - now) : 0, time = (at, ns) => { view().setBigInt64(at, BigInt(Math.floor(ns / 1e9)), true); view().setBigInt64(at + 8, BigInt(Math.floor(ns % 1e9 / 1000)), true); }, out = c.nr === 102 ? b : d;
			if (out) { time(Number(out), q.every ?? 0); time(Number(out) + 16, left); } if (c.nr === 102) return 0n; const get = (at) => Number(view().getBigInt64(at, true)) * 1e9 + Number(view().getBigInt64(at + 8, true)) * 1000; this.host.wind?.(); q.every = get(Number(b)); const first = get(Number(b) + 16); q.alarm = first ? now + first : 0; return 0n;
		}
		case 132: { if (b) { u8(b, 24).set(p.altstack ?? new Uint8Array([0, 0, 0, 0, 0, 0, 0, 0, 2])); } if (a) p.altstack = u8(a, 24).slice(); return 0n; }	// sigaltstack: remembered, not used
		case 133: { // rt_sigsuspend: the mask holds until a handler has run
			if (!c.waits) { c.waits = true; c.old = p.blocked; p.blocked = view().getBigInt64(Number(a), true); } if (!interrupted(p)) return BLOCK; p.unmask = c.old; return E.INTR;
		}
		case 136: view().setBigInt64(Number(a), p.pending.reduce((s, x) => s | 1n << BigInt(x.sig - 1), 0n), true); return 0n;	// rt_sigpending
		case 137: { // rt_sigtimedwait
			const want = view().getBigInt64(Number(a), true), i = p.pending.findIndex((s) => want >> BigInt(s.sig - 1) & 1n); if (d) c.until ??= Number(this.host.now()) + Number(view().getBigInt64(Number(d), true)) * 1e9 + Number(view().getBigInt64(Number(d) + 8, true));
			if (i >= 0) { const [s] = p.pending.splice(i, 1); if (b) { u8(b, 128).fill(0); view().setInt32(Number(b), s.sig, true); view().setInt32(Number(b) + 8, s.code, true); view().setInt32(Number(b) + 16, s.from, true); } return BigInt(s.sig); } return Number(this.host.now()) >= c.until ? E.AGAIN : BLOCK;
		}
		case 95: { // waitid: P_ALL, P_PID, P_PGID
			if (!p.children.size) return E.CHILD;
			for (const pid of p.children) { const q = this.procs.get(pid); if (a === 1n && BigInt(pid) !== b || a === 2n && BigInt(q.group) !== (b || BigInt(p.leader.group)) || q.at !== "zombie") continue;
				if (d) { u8(d, 128).fill(0); const v = view(), at = Number(d), sig = q.status & 127; v.setInt32(at, 17, true); v.setInt32(at + 8, sig ? 2 : 1, true); v.setInt32(at + 16, pid, true); v.setInt32(at + 20, 1000, true); v.setInt32(at + 24, sig || q.status >> 8, true); }
				if (!(e & 0x1000000n)) { p.children.delete(pid); this.procs.delete(pid); } return 0n; }
			if (a === 1n && !p.children.has(Number(b))) return E.CHILD; if (e & WNOHANG) { if (d) u8(d, 128).fill(0); return 0n; } return interrupted(p) ? E.INTR : BLOCK;
		}
		case 173: return BigInt(p.ppid);
		case 154: case 155: { const q = a ? this.procs.get(Number(a)) : p.leader; if (!q) return E.SRCH; if (c.nr === 155) return BigInt(q.leader.group); q.leader.group = Number(b) || q.leader.pid; return 0n; }	// setpgid, getpgid
		case 174: case 175: case 176: case 177: return 1000n;
		case 260: { // wait4
			if (!p.children.size) return E.CHILD;
			for (const pid of a > 0n ? [Number(a)] : p.children) {
				if (!p.children.has(pid)) return E.CHILD;
				const q = this.procs.get(pid); if (q.at !== "zombie") continue;
				if (b) view().setInt32(Number(b), q.status, true);
				p.children.delete(pid); this.procs.delete(pid); return BigInt(pid);
			}
			return d & WNOHANG ? 0n : interrupted(p) ? E.INTR : BLOCK;
		}
		case 278: this.host.random(u8(a, b)); return b;
		case 222: { // mmap: private and anonymous only, at the program's end, as Unkernel gives memory
			if ((e & 0x3fn) !== 0x22n) return E.NOSYS; const n = Math.ceil(Number(b) / 65536); if (!n) return E.INVAL;
			try { return BigInt(p.memory.grow(n)) << 16n; } catch { return -12n; }
		}
		case 1000: { // ld.so has read a shared file's data and wants its instance: file, where the data are, where its functions go in the table (-1: at its end).  All threads get one, each its own.
			const f = fd(a); if (!f?.path) return E.BADF; const at = d < 0n ? p.table.length : Number(d), file = [this.program(f.path), Number(b), at]; p.files.push(file); for (const q of this.threads(p)) this.part(q, ...file); return BigInt(at);
		}
		case 436: for (let n = Number(a); n < p.fds.length && n <= Number(b); n++) if (fd(n)) { if (d & 4n) p.cloexec.add(n); else this.drop(p, n); } return 0n;
		default: this.host.unknown?.(c.nr); return E.NOSYS;
		}
	}
}
/** The memory from AT on, without the pages that are all zero: [[address, bytes]...]. */
function pieces(memory, at) {
	const u8 = new Uint8Array(memory.buffer), words = new BigInt64Array(memory.buffer), list = [];
	for (let end; at < u8.length; at = end) { end = (Math.floor(at / PAGE) + 1) * PAGE; for (let i = at >> 3; i < end / 8; i++) if (words[i]) { list.push([at, u8.slice(at, end)]); break; } }
	return list;
}
const interrupted = (p) => p.pending.some((s) => !(p.blocked >> BigInt(s.sig - 1) & 1n));
const set32 = (memory, at, n) => new DataView(memory.buffer).setInt32(Number(at), n, true);
/** Where that begins which programs at rest on one memory still need: at the lowest stack pointer, if that is in the first stack.  A thread has its stack in the
    heap, above the data; where no other thread is left on the first stack, everything counts, for a pointer into that may be left. */
const lowest = (programs) => Math.min(...programs.map((p) => p.part.sp <= p.program.top ? Number(p.part.sp) : 0));
const innermost = (p) => { let part = p.part; while (part.inner) part = part.inner; return part; };
const copy = (from, to, at) => new Uint8Array(to.buffer).set(new Uint8Array(from.buffer, at), at);
export const cstring = (p, at) => { const u8 = new Uint8Array(p.memory.buffer), end = u8.indexOf(0, Number(at)); return new TextDecoder().decode(u8.slice(Number(at), end)); };
/** What stat tells about a file, as arm64 has it: numbers, or bigints for a real file. */
export function putStat(p, to, s) {
	const at = Number(to), v = new DataView(p.memory.buffer); new Uint8Array(p.memory.buffer, at, 128).fill(0);
	["dev", "ino", null, null, "rdev", null, "size", null, "blocks"].forEach((k, i) => k && v.setBigInt64(at + i * 8, BigInt(s[k] ?? 0), true)); ["mode", "nlink", "uid", "gid"].forEach((k, i) => v.setUint32(at + 16 + i * 4, Number(s[k] ?? 0), true)); v.setInt32(at + 56, 4096, true);
	["atimeNs", "mtimeNs", "ctimeNs"].forEach((k, i) => { v.setBigInt64(at + 72 + i * 16, (s[k] ?? 0n) / 1000000000n, true); v.setBigInt64(at + 80 + i * 16, (s[k] ?? 0n) % 1000000000n, true); });
}
