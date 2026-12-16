// ci/unkernel-boot.mjs SEEDDIR: what ci/unkernel-seed made in SEEDDIR
// (its seed.json names it), booted as the page boots it, under Node:
// Unkernel's kernel beside the seed (vmlinux32-<sha256>.wasm,
// sw/unkernel's) through the SDK beside it (sdk-<tree>/, sw/unkernel's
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
// works: these checks are its), and the kernel's release naming it
// Unkernel's (-unkernel: what swctl picks Unkernel's world by, common.sh's
// reg_manifest); a snapshot it runs on from (the page's suspend);
// nitro's poweroff, and the kernel's exit.
// The seed job's boot test (NOTES, "Unkernel boots Fluffy as a machine
// does": a recipe's CHECK has its packages only as mounts, not as a
// seed).  Exits 0 when every check passed; the console goes to stdout.
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const [dir] = process.argv.slice(2);
if (!dir) {
	console.error("usage: node ci/unkernel-boot.mjs SEEDDIR");
	process.exit(2);
}
// The page's line (the loader's, index.html on the branch pages): the seed /dev/wda, its sprout
// /dev/wdb, mounted by the kernel as one root; Fluffy's PID 1; the
// kernel's errors alone on the console; written data on the disk within
// about a second (writeback and btrfs's commit each second).
const CMDLINE = "console=hvc0 loglevel=4 root=/dev/wdb rootfstype=btrfs rootflags=device=/dev/wda,device=/dev/wdb,commit=1 rw init=/swmount" +
	" sysctl.vm.dirty_expire_centisecs=100 sysctl.vm.dirty_writeback_centisecs=100";
const man = JSON.parse(fs.readFileSync(path.join(dir, "seed.json"), "utf8"));
const kernel = path.join(dir, man.kernel.file);
const { createKernel, openDisk, createImageFromKwsparse } = await import(path.resolve(dir, man.sdk.dir, "js/node.js"));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "unkernel-boot-"));
const data = path.join(tmp, "data.img");
await createImageFromKwsparse(data, fs.readFileSync(path.join(dir, man.data.file)));

const t0 = performance.now();
const s = () => ((performance.now() - t0) / 1000).toFixed(1) + " s";
const say = (m) => console.error(`unkernel-boot: ${m} (${s()})`);
let out = "";
let failed = 0;
const check = (ok, what) => {
	say(`${ok ? "ok" : "FAIL"}: ${what}`);
	if (!ok) failed++;
};
const vm = await createKernel({
	kernel, initrd: null, cmdline: CMDLINE, memoryMiB: 1024,
	disks: [await openDisk(path.join(dir, man.seed.file), { readOnly: true }), await openDisk(data)],
	log: (m) => console.error(`[host] ${m}`),
});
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
try {
	await until(/login: root \(automatic login\)/, 300);
	say("root logged in on the console by itself");
	// root's shell on hvc0: the processes whose input is the console.
	let shells = "";
	for (let i = 0; i < 30 && !/^0 -?bash$/m.test(shells); i++)
		shells = await sh("sleep 1; for p in /proc/[0-9]*; do if test \"$(readlink $p/fd/0)\" == /dev/hvc0; then echo \"$(stat -c %u $p) $(cat $p/comm)\"; fi; done");
	check(/^0 -?bash$/m.test(shells), `root's shell on hvc0 (${shells.replace(/\n/g, ", ")})`);
	check(/^[0-9a-f]{32}$/.test(await sh("cat /etc/machine-id")), "the machine's ID, made at its first boot");
	check(/^\/sw\/nitro\/bin\/nitro /.test(await sh("tr '\\0' ' ' < /proc/1/cmdline")), "PID 1 is nitro (exec'd by /swmount)");
	check(await sh("findmnt -no FSTYPE /") === "btrfs", "the root is btrfs");
	// (The kernel's view: base has no btrfs-progs.)
	check(await sh("ls /sys/fs/btrfs/*/devices | sort | tr '\\n' ' '") === "wda wdb", "the root is the seed and its sprout");
	// The line's writeback and commit took (the kernel's sysctl.*, btrfs's commit=).
	check(await sh("cat /proc/sys/vm/dirty_expire_centisecs /proc/sys/vm/dirty_writeback_centisecs | tr '\\n' ' '") === "100 100", "dirty data written back after a second, each second");
	check(/(^|,)commit=1(,|$)/.test(await sh("findmnt -no OPTIONS /")), "btrfs commits each second");
	check(await sh("awk '$1 == \"none\"' /etc/sw/fstab") === 'none system none X-fluffy.needs="unkernel-system" 0 0', "the group system holds unkernel-system alone");
	const release = await sh("uname -r");
	check(/-unkernel\+?$/.test(release), `the kernel's release names it Unkernel's, swctl's pick (${release})`);
	// (nitro starts it with the rest; up within seconds.  Read here:
	// base has no grep.)
	let list = "";
	for (let i = 0; i < 30 && !/^UP kwtty /m.test(list); i++)
		list = await sh("sleep 1; nitroctl list");
	check(/^UP kwtty /m.test(list), "kwtty is up");
	// The machine can be saved, as the page saves it when a phone hides
	// its tab: every task parks (btrfs's kernel threads too: our Unkernel
	// fork's park points), and it runs on from the snapshot.  (Tried
	// three times, a second apart, as the page does: a snapshot is
	// refused while the host's own queues aren't empty, kwtty's packets.)
	let saved = "";
	for (let i = 0; i < 3 && saved !== "ok"; i++)
		saved = await vm.snapshot().then(() => "ok", async (e) => { await new Promise((r) => setTimeout(r, 1000)); return e.message; });
	check(saved === "ok" && await sh("echo on") === "on", `the machine saved, and running on (${saved})`);
	vm.exec("/sw/nitro/bin/poweroff", [], { user: "root" }).catch(() => {});
	const x = await Promise.race([vm.exited, new Promise((r) => setTimeout(() => r("timeout"), 60000))]);
	check(x !== "timeout", `the kernel exited after nitro's poweroff (${JSON.stringify(x)})`);
} catch (e) {
	check(false, e.message);
}
fs.rmSync(tmp, { recursive: true, force: true });
say(failed ? `${failed} check(s) failed` : "every check passed");
process.exit(failed ? 1 : 0);
