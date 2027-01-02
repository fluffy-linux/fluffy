// ci/unkernel-boot.mjs SEEDDIR [--cpus N | --add PKG]: what
// ci/unkernel-seed made in SEEDDIR
// (its seed.json names it), booted as the page boots it, under Node:
// Unkernel's kernel beside the seed (vmlinux32.wasm.gz,
// sw/unkernel's) through the SDK beside it (sdk/, sw/unkernel's
// part unkernel-sdk: its js/node.js), the two a browser pins with the
// seed, of its world (so that what is published has booted), with no
// initramfs, the seed the first disk, read-only, and a data disk made
// from the template (its sprout) the second, on the kernel's line the
// page gives it.  Then, once the console has logged root in by itself
// (unkernel-system's hvc0.autologin, the user's "Auto root login, yes":
// agetty's "login: root (automatic login)", and root's shell on hvc0),
// the machine's own ID, made by that first boot (the seed has none:
// core-services' SYS/setup is its one place): Fluffy's own
// PID 1 (/swmount's exec of nitro) on the two-device root, the group
// system holding unkernel-system alone, kwtty up (the SDK's vm.exec
// works: these checks are its), and the kernel's machine wasm64 (what
// swctl picks Unkernel's world by, libfluffy's fl_reg_manifest); the network as the page gives it one (the SDK's
// NetStack): unkernel-system's kwnet set the address and the route the
// SDK fixes, and a name resolved by its resolv.conf's server, the
// NetStack's (its backend here a stand-in that knows one name and
// connects nowhere: the test needs no internet); nitro's poweroff, and
// the kernel's exit.
// The seed job's boot test (NOTES, "Unkernel boots Fluffy as a machine
// does": a recipe's CHECK has its packages only as mounts, not as a
// seed).  Exits 0 when every check passed; the console goes to stdout.
//
// With --cpus N, the same on N processors: the kernel built for several
// (vmlinux32-smp.wasm.gz), each processor a thread of Node's.
//
// With --add PKG (the light lane's test: NOTES, "Light: a small browser
// world first, the full world behind it"; the user, 2026-12-20: "Light
// mode should do a boot, add, remove, for x86_64, arm64, unkernel"), the
// network is the real one (the SDK's directBackend: this machine's
// sockets and resolver, as the page's relay gives a browser's), a name
// resolved through it, and then the seed's own swctl adds PKG from the
// world its source names, as a visitor's does: PKG in PID 1's /sw (the
// new generation's: the shell that ran swctl keeps its own until it ends,
// as a console's does until logout), its bin/PKG --version run there; and
// removes it, PKG gone from PID 1's /sw.
//
// Last, in every mode, its disks as a browser has them (Node reads files):
// the data disk, in memory over its template, is exported while the machine
// writes to it, and a second machine boots from the exported image, the
// seed over HTTP, of which only KEEP bytes stay in memory.
import fs from "node:fs";
import http from "node:http";
import path from "node:path";

const [dir, flag, value, ...more] = process.argv.slice(2);
const add = flag === "--add" ? value : null, cpus = flag === "--cpus" ? Number(value) : 1;
if (!dir || more.length || (flag && !/^[a-z0-9][a-z0-9+._-]*$/.test(add ?? "") && !(Number.isInteger(cpus) && cpus > 1))) {
	console.error("usage: node ci/unkernel-boot.mjs SEEDDIR [--cpus N | --add PKG]");
	process.exit(2);
}
// The page's line (the loader's, index.html on the branch pages): the seed /dev/wda, its sprout
// /dev/wdb, mounted by the kernel as one root; Fluffy's PID 1; the
// kernel's errors alone on the console; no address randomization, so
// that the emulator can use translated code again; written data on the
// disk within about a second (writeback and btrfs's commit each second).
const CMDLINE = "console=hvc0 loglevel=4 norandmaps root=/dev/wdb rootfstype=btrfs rootflags=device=/dev/wda,device=/dev/wdb,commit=1 rw init=/swmount" +
	" sysctl.vm.dirty_expire_centisecs=100 sysctl.vm.dirty_writeback_centisecs=100";
const man = JSON.parse(fs.readFileSync(path.join(dir, "seed.json"), "utf8"));
const kernel = path.join(dir, man[cpus > 1 ? "kernel-smp" : "kernel"].file);
const seed = path.join(dir, man.seed.file);
const { BaseDisk, CowDisk, HttpBase, NetStack, SparseBase, createKernel, decodeKwsparse, directBackend, openDisk, readKwsparse } =
	await import(path.resolve(dir, man.sdk.dir, "js/node.js"));
// What stays in memory of the seed over HTTP: less than in a browser
// (32 MiB), so that any seed is several times as large.
const KEEP = 8 * 1024 * 1024;

const t0 = performance.now();
const s = () => ((performance.now() - t0) / 1000).toFixed(1) + " s";
const say = (m) => console.error(`unkernel-boot: ${m} (${s()})`);
let out = "";
let failed = 0;
const check = (ok, what) => {
	say(`${ok ? "ok" : "FAIL"}: ${what}`);
	if (!ok) failed++;
};
// The network's backend (NetStack's: the host side of the guest's
// connections and its DNS lookups): one name, no connection; with --add,
// this machine's own.
const NAME = "fluffy.test", ADDR = "192.0.2.1";
const backend = add ? directBackend() : {
	lookup: async (name) => {
		if (name === NAME) return [ADDR];
		throw Object.assign(new Error(name), { code: "ENOTFOUND" });
	},
	connect: (addr, ev) => {
		setTimeout(() => ev.onClose(new Error("unkernel-boot: no connections")));
		return { write() {}, end() {}, destroy() {}, pause() {}, resume() {}, buffered: 0 };
	},
};
// A machine with these disks: its console (stdout has it too), and
// commands run in it.
const boot = async (disks) => {
	const vm = await createKernel({
		kernel, cpus, initrd: null, cmdline: CMDLINE, memoryMiB: man.memoryMiB, programsMiB: man.programsMiB,
		disks, net: new NetStack({ backend }),
		log: (m) => console.error(`[host] ${m}`),
	});
	let out = "";
	vm.onOutput((b) => {
		const t = Buffer.from(b).toString();
		out += t;
		process.stdout.write(t);
	});
	const until = (re, secs) => new Promise((resolve, reject) => {
		const t = setInterval(() => {
			if (re.test(out)) {
				clearInterval(t);
				resolve();
			}
		}, 20);
		setTimeout(() => {
			clearInterval(t);
			reject(new Error(`no ${re} on the console in ${secs} s`));
		}, secs * 1000);
	});
	const sh = async (cmd) => {
		const r = await vm.exec("/sw/bash/bin/bash", ["-c", `export PATH='/sw/*/bin'; ${cmd}`], { user: "root", timeout: 60000 });
		return Buffer.from(r.stdout).toString().trim();
	};
	// A command's status and its output (stderr into stdout), within secs.
	const run = async (cmd, secs) => {
		const r = await vm.exec("/sw/bash/bin/bash", ["-c", `export PATH='/sw/*/bin'; ${cmd} 2>&1`], { user: "root", timeout: secs * 1000 });
		return { code: r.exitCode, out: Buffer.from(r.stdout).toString().trim() };
	};
	return { vm, until, sh, run };
};
// The data disk, made from the template, in memory.
const data = new CowDisk(SparseBase.fromKwsparse(await readKwsparse(fs.readFileSync(path.join(dir, man.template.file)))));
const { vm, until, sh, run } = await boot([await openDisk(seed, { readOnly: true }), data]);
try {
	await until(/login: root \(automatic login\)/, 300);
	say("root logged in on the console by itself");
	// root's shell on hvc0: the processes whose input is the console.
	let shells = "";
	for (let i = 0; i < 30 && !/^0 -?bash$/m.test(shells); i++)
		shells = await sh("sleep 1; for p in /proc/[0-9]*; do if test \"$(readlink $p/fd/0)\" == /dev/hvc0; then echo \"$(stat -c %u $p) $(cat $p/comm)\"; fi; done");
	check(/^0 -?bash$/m.test(shells), `root's shell on hvc0 (${shells.replace(/\n/g, ", ")})`);
	const id = await sh("cat /etc/machine-id");
	check(/^[0-9a-f]{32}$/.test(id), "the machine's ID, made at its first boot");
	check(/^\/sw\/nitro\/bin\/nitro /.test(await sh("tr '\\0' ' ' < /proc/1/cmdline")), "PID 1 is nitro (exec'd by /swmount)");
	// (All but the first come up once the boot is over, at the machine's
	// first idle moment.)
	let online = "";
	for (let i = 0; i < 30 && online !== (cpus > 1 ? `0-${cpus - 1}` : "0"); i++)
		online = await sh(`${i ? "sleep 1; " : ""}cat /sys/devices/system/cpu/online`);
	check(online === (cpus > 1 ? `0-${cpus - 1}` : "0"), `${cpus} processor${cpus > 1 ? "s" : ""} (${online})`);
	check(await sh("findmnt -no FSTYPE /") === "btrfs", "the root is btrfs");
	// (The kernel's view: base has no btrfs-progs.)
	check(await sh("ls /sys/fs/btrfs/*/devices | sort | tr '\\n' ' '") === "wda wdb", "the root is the seed and its sprout");
	// The line's writeback and commit took (the kernel's sysctl.*, btrfs's commit=).
	check(await sh("cat /proc/sys/vm/dirty_expire_centisecs /proc/sys/vm/dirty_writeback_centisecs | tr '\\n' ' '") === "100 100", "dirty data written back after a second, each second");
	check(/(^|,)commit=1(,|$)/.test(await sh("findmnt -no OPTIONS /")), "btrfs commits each second");
	// (Lines filtered here, not by awk or grep: the seed has neither since
	// the C swctl, which needs no gawk, and base has no grep.)
	const groups = (await sh("cat /etc/sw/fstab")).split("\n").filter((l) => l.split(" ")[0] === "none");
	check(groups.join("\n") === 'none system none X-fluffy.needs="unkernel-system" 0 0', "the group system holds unkernel-system alone");
	const machine = await sh("uname -m");
	check(machine === "wasm64", `the kernel's machine, swctl's pick (${machine})`);
	// (nitro starts it with the rest; up within seconds.  Read here:
	// base has no grep.)
	let list = "";
	for (let i = 0; i < 30 && !/^UP kwtty /m.test(list); i++)
		list = await sh("sleep 1; nitroctl list");
	check(/^UP kwtty /m.test(list), "kwtty is up");
	// The network (unkernel-system's kwnet, a one-shot: done, not failed
	// or run again), with the SDK's addresses (js/core/net.ts), and DNS
	// through unkernel-system's resolv.conf to NetStack's server (glibc's
	// getent: base has no other resolver's client).
	for (let i = 0; i < 30 && !/^ONESHOT kwnet /m.test(list); i++)
		list = await sh("sleep 1; nitroctl list");
	check(/^ONESHOT kwnet /m.test(list), "kwnet set the network up, once");
	check((await sh("ip -4 -o address show dev eth0")).split(/\s+/)[3] === "10.0.2.15/24", "the guest's address, 10.0.2.15/24");
	check(await sh("ip -4 route show default") === "default via 10.0.2.2 dev eth0", "its route, by the gateway 10.0.2.2");
	if (add) {
		const name = "ghcr.io", got = await sh(`getent hosts ${name} | tr -s " "`);
		check(new RegExp(`^[0-9a-f.:]+ ${name.replace(".", "\\.")}$`, "m").test(got), `${name} resolved through the SDK's DNS server, 10.0.2.3 (${got.split("\n")[0]})`);
	} else
		check(await sh(`getent hosts ${NAME} | tr -s " "`) === `${ADDR} ${NAME}`, "a name resolved by the SDK's DNS server, 10.0.2.3");
	if (add) {
		// The seed's own swctl, from the world its source names, over the
		// network (minutes: the kernel is WebAssembly).  PID 1's /sw, the
		// new generation's, read through its root (chroot: coreutils').
		let r = await run(`swctl add ${add}`, 1200);
		console.error(r.out);
		check(r.code === 0, `swctl add ${add} (${r.code})`);
		r = await run(`chroot /proc/1/root /sw/${add}/bin/${add} --version | head -n 1`, 120);
		check(r.code === 0 && r.out !== "", `${add} in the new generation's /sw runs (${r.out.split("\n")[0]})`);
		r = await run(`swctl remove ${add}`, 1200);
		console.error(r.out);
		check(r.code === 0, `swctl remove ${add} (${r.code})`);
		check(await sh(`if test -e /proc/1/root/sw/${add}; then echo there; else echo gone; fi`) === "gone", `${add} gone from the new generation's /sw`);
	}
	// The export takes the image's header, then waits until the machine has
	// written: what follows is the disk of the moment it began all the same.
	await sh("echo before > /root/export; sync");
	const image = [];
	const { blocks } = await data.exportTo(new WritableStream({
		write: async (piece) => {
			image.push(piece);
			if (image.length === 1)
				check(await sh("echo after > /root/export; head -c 32M /dev/urandom > /root/more; sync; cat /root/export") === "after", "the machine writes while its data disk is exported");
		},
	}));
	vm.exec("/sw/nitro/bin/poweroff", [], { user: "root" }).catch(() => {});
	const x = await Promise.race([vm.exited, new Promise((r) => setTimeout(() => r("timeout"), 60000))]);
	check(x !== "timeout", `the kernel exited after nitro's poweroff (${JSON.stringify(x)})`);

	const size = fs.statSync(seed).size;
	const server = http.createServer((q, r) => {
		const [, from, to] = /^bytes=(\d+)-(\d+)$/.exec(q.headers.range).map(Number);
		r.writeHead(206, { "content-range": `bytes ${from}-${to}/${size}`, "content-length": to - from + 1, etag: '"seed"' });
		fs.createReadStream(seed, { start: from, end: to }).pipe(r);
	});
	await new Promise((r) => server.listen(0, "127.0.0.1", r));
	const base = await HttpBase.open(`http://127.0.0.1:${server.address().port}/`, { strict: true, keep: KEEP });
	const second = await boot([new BaseDisk(base), new CowDisk(SparseBase.fromKwsparse(decodeKwsparse(Buffer.concat(image))))]);
	await second.until(/login: root \(automatic login\)/, 300);
	check(await second.sh("cat /etc/machine-id") === id, `a second machine boots from the export (${blocks} blocks), the seed over HTTP`);
	check(await second.sh("cat /root/export; ls /root/more 2> /dev/null") === "before", "its disk is that of the moment the export began");
	// Every image of a package, more than stays in memory, each block
	// checked by btrfs.
	const read = await second.run("cat /var/lib/sw/*/* > /dev/null; cat /sys/fs/btrfs/*/devinfo/*/error_stats", 300);
	check(read.code === 0 && !/[1-9]/.test(read.out), `btrfs finds no fault in it (${read.out.replace(/\n/g, ", ")})`);
	const kept = base.chunks.size * base.chunkSize;
	check(base.stats.bytes > KEEP && kept <= KEEP, `${kept >> 20} MiB of the seed stay in memory, of ${base.stats.bytes >> 20} fetched`);
	await second.vm.stop();
	server.close();
} catch (e) {
	check(false, e.message);
}
say(failed ? `${failed} check(s) failed` : "every check passed");
process.exit(failed ? 1 : 0);
