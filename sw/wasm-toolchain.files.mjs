// files.mjs: what real programs need beside machine.mjs: the system calls about files, done by Node, and this PC's own programs (cat, grep, sort ...), which bash's tests
// start and which nobody has built for WebAssembly yet.  Nothing here belongs to the design: Linux has all this itself.
import * as fs from "node:fs";
import { spawnSync } from "node:child_process";
import { tmpdir } from "node:os";
import { resolve } from "node:path";
import { BLOCK, E, cstring, putStat } from "./machine.mjs";

const CWD = -100n, EMPTY_PATH = 0x1000n, NOFOLLOW = 0x100n, REMOVEDIR = 0x200n, big = { bigint: true }, error = (e) => BigInt(-Math.abs(e.errno ?? 22));
const ok = (f) => { try { f(); return 0n; } catch (e) { return error(e); } };

/** Opens a file again in another process or tab, for a machine that was stored. */
export function reopen(f) { f.host = fs.openSync(f.path, f.flags & 0o2003); }

/** The answer to a system call, or undefined if it isn't one of these. */
export function files(m, p, c) {
	const [a, b, d, e, g] = c.a, q = p.leader, view = () => new DataView(p.memory.buffer), u8 = (at, n) => new Uint8Array(p.memory.buffer, Number(at), Number(n)), fd = (n) => p.fds[Number(n)], now = () => Number(m.host.now());
	const from = (dir) => dir === CWD ? q.cwd : fd(dir)?.path ?? "/", path = (dir, at) => named(resolve(from(dir), cstring(p, at))), put = (at, text) => { u8(at, text.length).set(text); return BigInt(text.length); };
	// /proc/self/fd/N and /dev/fd/N are the process's own files, not Node's: a file by its number here.  (A pipe between programs has none.)
	const OWN = /^\/(?:proc\/(?:thread-)?self|dev)\/fd\/(\d+)(?=\/|$)/, named = (name) => m.host.rooted(name.replace(OWN, (all, n) => fd(n)?.host !== undefined ? `/proc/self/fd/${fd(n).host}` : all));
	switch (c.nr) {
	case NATIVE: return native(m, p, c);
	case 33: { const mode = Number(d), name = path(a, b); if ((mode & 0o170000) === 0o10000) { const s = spawnSync("mkfifo", ["-m", (mode & 0o777 & ~q.mask).toString(8), name]); return s.status ? -17n : 0n; } if (mode & 0o170000 && (mode & 0o170000) !== 0o100000) return E.PERM; return ok(() => fs.closeSync(fs.openSync(name, "wx", mode & 0o777 & ~q.mask))); }	// mknodat
	case 34: return ok(() => fs.mkdirSync(path(a, b), Number(d) & ~q.mask));
	case 35: return ok(() => d & REMOVEDIR ? fs.rmdirSync(path(a, b)) : fs.unlinkSync(path(a, b)));
	case 36: return ok(() => fs.symlinkSync(cstring(p, a), path(b, d)));
	case 37: return ok(() => fs.linkSync(path(a, b), path(d, e)));
	case 38: case 276: return ok(() => fs.renameSync(path(a, b), path(d, e)));
	case 46: return ok(() => fs.ftruncateSync(fd(a).host, Number(b)));
	case 48: case 439: return ok(() => fs.accessSync(path(a, b), Number(d)));
	case 49: { const to = path(CWD, a); return ok(() => { fs.readdirSync(to); q.cwd = to; }); }	// chdir
	case 50: return ok(() => { q.cwd = fd(a).path; });
	case 52: return ok(() => fs.fchmodSync(fd(a).host, Number(b)));
	case 53: return ok(() => fs.chmodSync(path(a, b), Number(d)));
	case 56: { // openat; one of the process's own files is opened anew, a pipe or a terminal is the same again
		const given = resolve(from(a), cstring(p, b)).replace(/^\/dev\/std(in|out|err)$/, (all, n) => `/dev/fd/${{ in: 0, out: 1, err: 2 }[n]}`), own = given.match(OWN), old = own?.[0] === given ? fd(own[1]) : null, name = named(given), flags = Number(d), x = !!(d & 0o2000000n);
		if (own && !fd(own[1])) return E.NOENT; if (old && !old.path) return BigInt(m.put(p, old, -1, x));
		if (name === "/dev/tty") return E.NXIO;
		if (flags & 0o20000000) return -95n;	// O_TMPFILE, which not every file system has: who asks for it can do without
		let host; const r = ok(() => { host = fs.openSync(name, flags & 0o3703 | (flags & 0o40000 && 0o200000), Number(e) & ~q.mask); }); return r || BigInt(m.put(p, { host, path: old?.path ?? name, at: 0, flags }, -1, x));	// (arm64 has other numbers for O_DIRECTORY)
	}
	case 61: { // getdents64
		const f = fd(a); if (!f?.path) return E.NOTDIR; try { f.list ??= [".", "..", ...fs.readdirSync(f.path)]; } catch (x) { return error(x); }
		let n = 0; for (; f.at < f.list.length; f.at++) {
			const name = Buffer.from(f.list[f.at] + "\0"), size = 19 + name.length + 7 & ~7, at = Number(b) + n; if (n + size > d) break;
			view().setBigUint64(at, BigInt(f.at + 1), true); view().setBigInt64(at + 8, BigInt(f.at + 1), true); view().setUint16(at + 16, size, true); view().setUint8(at + 18, 0); put(at + 19, name); n += size;
		}
		return BigInt(n);
	}
	case 62: { const f = fd(a); if (!f) return E.BADF; if (!f.path) return E.SPIPE; f.list = null; f.at = Number(b) + [0, f.at, d === 2n ? fs.fstatSync(f.host).size : 0][Number(d)]; return BigInt(f.at); }	// lseek
	case 63: case 67: { // read, pread64
		const f = fd(a); if (!f?.path) return; let n; const r = ok(() => { n = fs.readSync(f.host, u8(b, d), 0, Number(d), /^\/dev\//.test(f.path) ? null : c.nr === 63 ? f.at : Number(e)); }); if (r) return r;
		if (c.nr === 63) f.at += n; return BigInt(n);
	}
	case 64: { const f = fd(a); return f?.path ? write(m, p, f, u8(b, d)) : undefined; }
	case 72: { // pselect6
		let n = 0; const sets = [b, d, e].map((at) => at && view().getBigUint64(Number(at), true)), out = [0n, 0n, 0n];
		for (let i = 0; i < a; i++) [0x1, 0x4, 0].forEach((want, k) => { if (sets[k] >> BigInt(i) & 1n && ready(fd(i)) & (want | 0x10)) { out[k] |= 1n << BigInt(i); n++; } });
		if (g) c.until ??= now() + Number(view().getBigInt64(Number(g), true)) * 1e9 + Number(view().getBigInt64(Number(g) + 8, true));
		if (!n && now() < (c.until ?? Infinity)) return p.pending.length ? E.INTR : BLOCK; [b, d, e].forEach((at, k) => at && view().setBigUint64(Number(at), out[k], true)); return BigInt(n);
	}
	case 73: { // ppoll
		let n = 0; for (let i = 0; i < b; i++) { const at = Number(a) + i * 8, r = ready(fd(view().getInt32(at, true))) & (view().getInt16(at + 4, true) | 0x10); view().setInt16(at + 6, r, true); if (r) n++; }
		if (d) c.until ??= now() + Number(view().getBigInt64(Number(d), true)) * 1e9 + Number(view().getBigInt64(Number(d) + 8, true));
		return !n && now() < (c.until ?? Infinity) ? p.pending.length ? E.INTR : BLOCK : BigInt(n);
	}
	case 78: {	// readlinkat; /proc/self/fd/N is the process's own: where the file is now; and /proc/self/exe the program, which finds its libraries by it ($ORIGIN)
		if (cstring(p, b) === "/proc/self/exe") { let to = resolve(q.cwd, p.program.name); try { to = fs.realpathSync(m.host.rooted(to)); const root = m.host.root && fs.realpathSync(m.host.root); if (root && to.startsWith(root + "/sw/")) to = to.slice(root.length); } catch {} return put(d, Buffer.from(to).subarray(0, Number(e))); }
		const own = /^\/(?:proc\/self|dev)\/fd\/(\d+)$/.exec(cstring(p, b)), f = own && fd(own[1]); if (own && !f) return E.NOENT;
		if (own) { let to = f.path ?? "pipe:[1]"; try { if (f.host !== undefined && f.path) to = fs.readlinkSync(`/proc/self/fd/${f.host}`); } catch {} return put(d, Buffer.from(to).subarray(0, Number(e))); }
	}
	try { return put(d, Buffer.from(fs.readlinkSync(path(a, b))).subarray(0, Number(e))); } catch (x) { return error(x); }	// readlinkat
	case 79: case 80: { // fstatat, fstat
		let s; const name = c.nr === 79 ? cstring(p, b) : "", f = fd(a), r = ok(() => { s = name ? (e & NOFOLLOW ? fs.lstatSync : fs.statSync)(named(resolve(from(a), name)), big) : f?.host !== undefined ? fs.fstatSync(f.host, big) : null; });
		if (name && !(c.nr === 80) && r) return r; if (!name && c.nr === 79 && !(e & EMPTY_PATH)) return E.NOENT; if (!s) return; putStat(p, c.nr === 80 ? b : d, s); return 0n;
	}
	case 291: { // statx: the same in another form
		let s; const name = cstring(p, b), f = fd(a), r = ok(() => { s = name ? (d & NOFOLLOW ? fs.lstatSync : fs.statSync)(named(resolve(from(a), name)), big) : f?.host !== undefined ? fs.fstatSync(f.host, big) : null; });
		if (r) return r; if (!name && (!(d & EMPTY_PATH) || !f)) return name === "" && f ? E.NOENT : E.BADF; const v = view(), at = Number(g); u8(at, 256).fill(0); s ??= { mode: f.pipe ? 0o10600n : 0o20600n };
		const w = (o, x) => v.setUint32(at + o, Number(x ?? 0), true), q = (o, x) => v.setBigUint64(at + o, BigInt(x ?? 0), true), t = (o, ns) => { q(o, (ns ?? 0n) / 1000000000n); w(o + 8, (ns ?? 0n) % 1000000000n); }, dev = (o, x = 0n) => { w(o, x >> 8n & 0xfffn); w(o + 4, x & 0xffn | x >> 12n & 0xfff00n); };
		w(0, 0x1fff); w(4, s.blksize ?? 4096); w(16, s.nlink ?? 1); w(20, s.uid); w(24, s.gid); v.setUint16(at + 28, Number(s.mode), true); q(32, s.ino); q(40, s.size); q(48, s.blocks); t(64, s.atimeNs); t(80, s.birthtimeNs); t(96, s.ctimeNs); t(112, s.mtimeNs); dev(128, s.rdev); dev(136, s.dev); q(144, s.dev); return 0n;	// (The mount's number, for which the file system's stands here: systemd wants one.)
	}
	case 88: { // utimensat: two times; "now" and "leave it" are numbers of nanoseconds
		const name = b ? cstring(p, b) : "", f = fd(a); let r = 0n; const now_ = Date.now() / 1000, at = (i) => { const s = Number(view().getBigInt64(Number(d) + i * 16, true)), n = Number(view().getBigInt64(Number(d) + i * 16 + 8, true)); return n === 0x3fffffff ? now_ : n === 0x3ffffffe ? null : s + n / 1e9; };
		return ok(() => { const file = name ? path(a, b) : null, old = file ? (e & NOFOLLOW ? fs.lstatSync : fs.statSync)(file) : fs.fstatSync(f.host); let [x, y] = d ? [at(0), at(1)] : [now_, now_]; x ??= old.atimeMs / 1000; y ??= old.mtimeMs / 1000; file ? (e & NOFOLLOW ? fs.lutimesSync : fs.utimesSync)(file, x, y) : fs.futimesSync(f.host, x, y); });
	}
	case 32: return 0n;	// flock: nobody else is there
	case 43: case 44: return ok(() => { const s = fs.statfsSync(c.nr === 43 ? path(CWD, a) : fd(a).path ?? "/", big), v = view(), at = Number(b); u8(b, 120).fill(0); [s.type, s.bsize, s.blocks, s.bfree, s.bavail, s.files, s.ffree].forEach((x, i) => v.setBigInt64(at + i * 8, x, true)); v.setBigInt64(at + 64, 255n, true); v.setBigInt64(at + 72, s.bsize, true); });	// statfs, fstatfs
	case 45: return ok(() => fs.truncateSync(path(CWD, a), Number(b)));
	case 47: return -95n;	// fallocate: not supported here
	case 54: return ok(() => { const own = (x) => x === 0xffffffffn || x === -1n ? null : Number(x), s = (g & NOFOLLOW ? fs.lstatSync : fs.statSync)(cstring(p, b) ? path(a, b) : fd(a).path); (g & NOFOLLOW ? fs.lchownSync : fs.chownSync)(cstring(p, b) ? path(a, b) : fd(a).path, own(d) ?? s.uid, own(e) ?? s.gid); });	// fchownat
	case 55: return ok(() => { const own = (x) => BigInt.asIntN(32, x) === -1n ? null : Number(x), s = fs.fstatSync(fd(a).host); fs.fchownSync(fd(a).host, own(b) ?? s.uid, own(d) ?? s.gid); });
	case 65: { let n = 0n; for (let i = 0; i < Number(d); i++) { const at = view().getBigInt64(Number(b) + i * 16, true), l = view().getBigInt64(Number(b) + i * 16 + 8, true); if (!l) continue; const r = m.answer(p, { nr: 63, a: [a, at, l] }); if (typeof r === "symbol" || r < 0n) return n || r; n += r; if (r < l) break; } return n; }	// readv
	case 68: { const f = fd(a); if (!f?.path) return E.SPIPE; let n; const r = ok(() => { n = fs.writeSync(f.host, u8(b, d), 0, Number(d), Number(e)); }); return r || BigInt(n); }	// pwrite64
	case 81: case 82: case 83: return 0n;	// sync, fsync, fdatasync
	case 90: return E.PERM;	// capget
	case 114: view().setBigInt64(Number(b), 0n, true); view().setBigInt64(Number(b) + 8, 1n, true); return 0n;	// clock_getres
	case 123: u8(d, Number(b)).fill(0); u8(d, 1)[0] = 1; return 8n;	// sched_getaffinity: one processor
	case 140: return 0n; case 141: return 20n;	// setpriority, getpriority
	case 143: case 144: case 145: case 146: case 147: case 149: case 151: case 152: return 0n;	// the ids: set to what they are
	case 148: case 150: [a, b, d].forEach((at) => view().setUint32(Number(at), 1000, true)); return 0n;	// getresuid, getresgid
	case 156: return BigInt(q.session ?? 1); case 157: q.session = q.group = q.pid; return BigInt(q.pid);	// getsid, setsid
	case 158: if (a) view().setUint32(Number(b), 1000, true); return 1n; case 159: return E.PERM;	// getgroups, setgroups
	case 163: { const v = b === 7n ? 1024n : -1n; [0, 8].forEach((o) => view().setBigInt64(Number(b) + o, v, true)); return 0n; }	// getrlimit
	case 167: if (a === 15n) return 0n; if (a === 16n) { u8(b, 16).fill(0); put(b, Buffer.from("program")); return 0n; } return E.INVAL;	// prctl: a name
	case 169: { const t = BigInt(Date.now()); view().setBigInt64(Number(a), t / 1000n, true); view().setBigInt64(Number(a) + 8, t % 1000n * 1000n, true); return 0n; }	// gettimeofday
	case 179: { const v = view(), at = Number(a); u8(a, 112).fill(0); v.setBigInt64(at, 1000n, true); v.setBigInt64(at + 32, 1n << 32n, true); v.setBigInt64(at + 40, 1n << 31n, true); v.setUint16(at + 80, m.procs.size, true); v.setUint32(at + 104, 1, true); return 0n; }	// sysinfo
	case 198: return -97n;	// socket: no such family
	case 285: return -18n; case 71: return E.INVAL;	// copy_file_range, sendfile: do it by hand
	case 437: return E.NOSYS; case 452: return ok(() => fs.chmodSync(path(a, b), Number(d)));	// openat2, fchmodat2
	case 129: { if (a > 0n) return; const group = a ? Number(-a) : q.group; let n = 0; for (const x of m.procs.values()) if (x.leader === x && x.group === group && x.at !== "zombie") { n++; if (b) m.send(x, Number(b), p.pid); } return n ? 0n : E.SRCH; }	// kill, to a group
	case 153: if (a) u8(a, 32).fill(0); return m.host.now() / 10000000n;	// times
	case 160: u8(a, 390).fill(0); ["Linux", "tab", "7.0.0", "#1", "wasm64", "(none)"].forEach((s, i) => put(Number(a) + i * 65, Buffer.from(s))); return 0n;	// uname
	case 165: u8(b, 144).fill(0); return 0n;	// getrusage
	case 166: { const old = q.mask; q.mask = Number(a) & 0o777; return BigInt(old); }	// umask
	case 261: if (e) { const v = b === 7n ? 1024n : b === 3n ? 8388608n : -1n; view().setBigInt64(Number(e), v, true); view().setBigInt64(Number(e) + 8, v, true); } return 0n;	// prlimit64
	}
}
const ready = (f) => !f ? 0x20 : f.end === "r" ? (f.pipe.data.length ? 0x1 : 0) | (f.pipe.w ? 0 : 0x10) : f.end === "w" ? 0x4 : 0x5;	// POLLIN, POLLOUT, POLLHUP, POLLNVAL
function write(m, p, f, bytes) {
	if (f.pipe) { if (f.pipe.r) f.pipe.data.push(...bytes); return BigInt(bytes.length); } if (!f.path) return BigInt(m.host.write(f.host, bytes));
	let n; const r = ok(() => { if (f.flags & 0o2000) f.at = fs.fstatSync(f.host).size; n = fs.writeSync(f.host, bytes, 0, bytes.length, /^\/dev\//.test(f.path) ? null : f.at); f.at += n; }); return r || BigInt(n);
}

export const NATIVE = 1 << 16;	// the "system call" in which one of this PC's own programs waits for its input
/** Can this PC run it?  NATIVE, or -errno. */
export function kind(path) { try { fs.accessSync(path, fs.constants.X_OK); return fs.statSync(path).isDirectory() ? -13 : /^(\x7fELF|#!)/.test(start(path)) ? NATIVE : -8; } catch (e) { return e.errno; } }
/** A script with "#!" on its first line: the program that reads it, and what the line gives it. */
export function script(path) { try { return start(path).match(/^#! *(\S+)(?: +(.*?))? *\n/)?.slice(1).filter(Boolean); } catch { return null; } }
function start(path) { const b = Buffer.alloc(256), f = fs.openSync(path); try { return b.toString("latin1", 0, fs.readSync(f, b, 0, 256, 0)); } finally { fs.closeSync(f); } }
/** Such a program runs at once and to its end.  So first all of its input must have been written; those that read none don't wait for it. */
const READ = /^(\[|awk|cat|cmp|comm|cut|diff|gawk|grep|egrep|fgrep|head|hexdump|join|mawk|od|paste|rev|sed|sort|split|sum|tac|tail|tee|tr|uniq|wc|xargs|xxd|sh|bash|dash|perl|python3)$/;
function native(m, p, { name, argv, env, until }) {
	const base = argv[0].split("/").at(-1); if (p.pending.length) { m.end(p, { signal: p.pending[0].sig }); return 0n; }
	if (base === "sleep") { until ??= p.part.call.until = Number(m.host.now()) + parseFloat(argv[1]) * 1e9; if (Number(m.host.now()) < until) return BLOCK; m.end(p, { status: 0 }); return 0n; }
	const f = p.fds[0], pipes = argv.map((a) => { const x = p.fds[a.match(/^\/dev\/fd\/(\d+)$/)?.[1]]; return x?.end === "r" && x.pipe; }); let input = "";
	if (pipes.some((x) => x?.w)) return BLOCK;	// <(...): it gets what comes from there as a file
	if (f?.pipe && READ.test(base)) { if (f.pipe.w) return BLOCK; input = Buffer.from(f.pipe.data.splice(0)); } else if (f?.path && !/^\/dev\//.test(f.path)) { input = Buffer.alloc(Math.max(0, fs.fstatSync(f.host).size - f.at)); f.at += fs.readSync(f.host, input, 0, input.length, f.at); }	// (a here-document has no name any more)
	const made = pipes.map((x, i) => { if (!x) return null; const file = `${tmpdir()}/park.${process.pid}.${i}`; fs.writeFileSync(file, Buffer.from(x.data.splice(0))); return file; });
	const r = spawnSync(name, argv.map((a, i) => made[i] ?? a).slice(1), { argv0: argv[0], env: Object.fromEntries(env.map((e) => [e.split("=")[0].replace(/^LD_/, "RUN_LD_"), e.slice(e.indexOf("=") + 1)])), cwd: p.cwd, input, maxBuffer: 1 << 28, timeout: 20000 });
	for (const file of made) if (file) fs.unlinkSync(file);
	for (const [n, out] of [[1, r.stdout], [2, r.stderr]]) if (out?.length && p.fds[n]) write(m, p, p.fds[n], out);
	m.end(p, r.signal ? { signal: 15 } : { status: r.status ?? 127 }); return 0n;
}
