// run.mjs [OPTION...] PROGRAM.wasm [ARG...]: a program of the WebAssembly world with its children, in Node, on machine.mjs instead of Linux.
//   --trace             each system call
//   --first=child       after a fork the child runs first (the parent does otherwise)
//   --save=fork         a program is saved at forks only: for one that was prepared for no more
//   --save=every[:N]    each system call (each N-th) is refused with "save yourself" first, the program goes on in a new instance on a copy of its memory
//   --save=random:SEED  the same at a third of the system calls, chosen by chance
//   --save=NR           the same at the system calls with this number
//   --polls=N           each N-th poll is answered with "save yourself", if the program has polls
//   --ticks=MS          another thread sets the word that programs prepared with --ticks look at, every MS milliseconds; then they poll, and are saved.  They need shared memory
//   --renew=MS          a stack that is older than this is built again at a poll or a system call, and once more after twice the time
//   --fuel=N            how much it may compute between two polls; with 1 it polls as often as it can
//   --again             fork for a program that isn't prepared: the child does everything once more from the start (see machine.mjs)
//   --file=PATH=FILE    what exec finds as PATH; otherwise it finds this PC's own files, if they are WebAssembly
//   --native            exec also starts this PC's own programs (files.mjs), for scripts that use them
//   --env=NAME=VALUE    for the program's environment (ours is for Node itself)
//   --to=FILE:N         when programs have been saved N times: put the whole machine into FILE and stop (exit status 99)
//   --from=FILE         go on with a machine from a FILE, in this new process
//   --root=DIR          a path that is there below DIR, too, means that file (as qemu's -L): so /sw/glibc is the world's and not this PC's; or RUN_ROOT in the environment
//   --all-env           the program gets our whole environment, but for RUN_...
//   --argv0=NAME        what it finds as its own name
//   --stats             a last line on standard error: system calls, saves, forks
//   --starts=N          runs the program N times, one after the other, and says how many ms each took; only the first has to read and compile (for measuring)
//   --load[=FILE,...]   only loads the program, and these files, and starts nothing (for measuring)
import { appendFileSync, existsSync, readFileSync, readSync, writeFileSync, writeSync } from "node:fs";
import { deserialize, serialize } from "node:v8";
import { randomFillSync } from "node:crypto";
import { Worker } from "node:worker_threads";
import { Machine } from "./machine.mjs";
import { files, kind, reopen, script } from "./files.mjs";

const args = process.argv.slice(2), opt = {}, others = new Map(), extra = [];
while (args[0]?.startsWith("--")) { const [, k, v] = args.shift().match(/^--([a-z0-9-]+)(?:=(.*))?$/s); if (k === "file") others.set(...v.split("=")); else if (k === "env") extra.push(v); else opt[k] = v ?? true; }
const root = opt.root ?? process.env.RUN_ROOT ?? "", rooted = (path) => root && path.startsWith("/") && !path.startsWith(root) && existsSync(root + path) ? root + path : path;
const io = (f) => { try { return f(); } catch (e) { return e.code === "EOF" ? 0 : -(e.errno ? Math.abs(e.errno) : 9); } };
const host = {
	read: (fd, u8) => io(() => readSync(fd, u8, 0, u8.length)), write: (fd, u8) => io(() => writeSync(fd, u8, 0, u8.length)), now: () => process.hrtime.bigint(), random: (u8) => randomFillSync(u8),
	sleep: (until) => { const ms = (until - Number(process.hrtime.bigint())) / 1e6; if (ms > 0) Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms); },
	file: (path) => { try { const b = readFileSync(others.get(path) ?? rooted(path)); return others.has(path) || b.readUInt32LE() === 0x6d736100 ? b : null; } catch { return null; } },
	files, reopen, root, rooted, cwd: process.cwd(), native: opt.native ? kind : undefined, script,
	trace: opt.trace ? (t) => writeSync(2, t + "\n") : null, unknown: process.env.RUN_UNKNOWN ? (nr) => appendFileSync(process.env.RUN_UNKNOWN, `${nr} ${args[0]}\n`) : undefined,
};
const [how, n] = String(opt.save ?? "wait").split(":"), o = { first: opt.first, save: how, again: opt.again };
if (how === "every") { o.save = (nr, i) => i % Number(n ?? 1) === 0; o.move = true; }
if (how === "random") { let x = Number(n ?? 1) * 2654435761 >>> 0 || 1; o.save = () => (x ^= x << 13, x ^= x >>> 17, x ^= x << 5, (x >>> 0) % 3 === 0); o.move = true; }
if (/^\d+$/.test(how)) { o.save = (nr) => nr === Number(how); o.move = true; }
// The clock: another thread that sets the word again and again in every memory.  With --ticks=auto:MS it starts when a program has an alarm or company, and a poll saves only if somebody else can run.
if (opt.ticks) {
	const [auto, ms] = opt.ticks.startsWith("auto") ? [true, opt.ticks.split(":")[1] ?? 20] : [false, opt.ticks], memories = []; let clock;
	const post = (memory) => { if (memory.buffer instanceof SharedArrayBuffer) clock.postMessage(memory); };
	host.wind = () => { if (clock) return; clock = new Worker(`const { parentPort, workerData: ms } = require("node:worker_threads"), words = [];
		parentPort.on("message", (m) => words.push(new Int32Array(m.buffer, 16, 1))); setInterval(() => words.forEach((w) => Atomics.store(w, 0, 1)), ms);`, { eval: true, workerData: Number(ms) }); clock.unref(); memories.splice(0).forEach(post); };
	host.clock = (memory) => { if (clock) post(memory); else memories.push(memory); };
	if (auto) o.polls = () => m.procs.size > 1; else { host.wind(); o.polls = () => true; o.move = true; }
}
if (opt.fuel) o.fuel = Number(opt.fuel); if (opt.renew) o.renew = Number(opt.renew); if (opt.polls) { o.polls = (i) => i % Number(opt.polls) === 0; o.move = true; }
const [to, stop] = opt.to?.split(":") ?? []; if (to) o.stop = () => m.saved >= Number(stop);
const renamed = Object.entries(process.env).filter(([k]) => k.startsWith("RUN_LD_")).map(([k, v]) => `${k.slice(4)}=${v}`);	// (start.c)
const m = new Machine(host, o), env = Object.entries(process.env).filter(([k]) => opt["all-env"] ? !/^RUN_/.test(k) : /^(PATH|HOME|LANG|LC_|TERM)/.test(k)).map(([k, v]) => `${k}=${v}`).concat(renamed, extra), argv = opt.argv0 !== undefined ? [opt.argv0, ...args.slice(1)] : args;
if (opt.starts) {
	const programs = new Map(), times = [];
	for (let i = 0; i < Number(opt.starts); i++) { const t = performance.now(), one = Object.assign(new Machine(host, o), { programs }); one.start(one.program(args[0]), args, env); one.run(); times.push((performance.now() - t).toFixed(2)); }
	console.error(times.join(" ")); process.exit();
}
if (opt.from) m.load(deserialize(readFileSync(opt.from))); else if (!host.file(args[0])) { console.error(`run.mjs: ${args[0]} is no WebAssembly program`); process.exit(126); } else m.start(m.program(args[0]), argv, env);
const p = [...m.procs.values()].find((p) => p.ppid === 1);
if (opt.load) { if (opt.load !== true) for (const f of opt.load.split(",")) m.program(f); process.exit(); }
if (!m.run()) { const bytes = serialize(m.store()); writeFileSync(to, bytes); if (opt.stats) console.error(`stored: ${m.procs.size} processes, ${bytes.length} bytes`); process.exit(99); }
if (opt.stats) console.error(`${m.calls} system calls, ${m.saved} saves, ${m.forks} forks, ${m.spawns} spawns, ${m.deep} waits below others` + (m.polled ? `, ${m.polled} polls` : "") + (m.renewed ? `, ${m.renewed} stacks renewed` : ""));
if (p.how.signal) { if (process.env.RUN_STACK) console.error(p.how.why?.stack); console.error(`${p.program.name}: signal ${p.how.signal}: ${p.how.why?.message}`); process.exitCode = 128 + p.how.signal; } else process.exitCode = p.how.status & 255;
