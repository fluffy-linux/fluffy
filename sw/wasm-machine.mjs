// wasm-machine.mjs KERNEL SDK: Unkernel, a Linux kernel in
// WebAssembly (KERNEL, its module; SDK, the library that runs it), for the
// programs of the world that a build or a test starts.  It runs beside them, in
// their sandbox: wasm-machine.start.c hands it each program,
// wasm-machine.host.c (host.node) serves it the sandbox's files, and
// wasm-machine.init.c (init) starts the programs in it.
//   File 3 is the socket on which the starters call.
import { readFileSync, writeSync } from "node:fs";
import { createRequire } from "node:module";
import { availableParallelism } from "node:os";

const [kernel, sdk, name = "localhost"] = process.argv.slice(2);
const { createKernel } = await import(`${sdk}/js/node.js`);
const host = createRequire(import.meta.url)("./host.node");
const init = readFileSync(new URL("init", import.meta.url));
const say = (text) => writeSync(2, `machine: ${text}\n`);

// The kernel's first root: init, and a console for what that says.  (A cpio of
// the format "newc": thirteen numbers, the name, the bytes.)
const pad = (b) => Buffer.concat([b, Buffer.alloc(-b.length & 3)]);
const entry = (name, mode, data = Buffer.alloc(0), major = 0, minor = 0) => {
	const numbers = [0, mode, 0, 0, 1, 0, data.length, 0, 0, major, minor, name.length + 1, 0];
	const head = "070701" + numbers.map((n) => n.toString(16).padStart(8, "0")).join("");
	return Buffer.concat([pad(Buffer.from(`${head}${name}\0`)), pad(data)]);
};
const initrd = Buffer.concat([
	entry("dev", 0o40755), entry("dev/console", 0o20600, undefined, 5, 1),
	entry("root", 0o40755), entry("init", 0o100755, init), entry("TRAILER!!!", 0),
]);

// (As many processors as the phase has, but four at most: beside the programs
// there is what starts them.  Memory, at most: a gigabyte for the kernel, files
// among it, and the library's four for all programs, as many as one can
// address.)
const vm = await createKernel({
	kernel, initrd, cpus: Math.min(4, availableParallelism()), memoryMiB: 1024,
	log: say, onOutput: (bytes) => writeSync(2, bytes),
	// (kw.trust: the programs that a build has just made are run as they are, as
	// the system will run them.)
	cmdline: `console=hvc0 rdinit=/init norandmaps panic=-1 loglevel=4 kw.trust hostname=${name}`,
});
vm.exited.then((how) => {
	say(`the kernel has ended: ${JSON.stringify(how)}`);
	process.exit(1);
});

// Its connections, by the numbers that host.node has for them (TO_FILES,
// TO_CONTROL, and one for each program of this PC's that it starts): what it
// sends on one, or nothing when that ends, goes to host.take; what the host has
// for it, to the writer.
const writers = [];
const listen = (port, number) => vm.vsock.listen(port, async (c) => {
	const n = number ?? Math.max(2, writers.length);
	const writer = writers[n] = c.writable.getWriter();
	try {
		for await (const bytes of c.readable) host.take(n, bytes);
	} catch {
		// (The machine's kernel resets one whose caller is killed as it calls.)
	}
	if (n < 2) {
		say(`it has left port ${port}`);
		process.exit(1);
	}
	host.take(n, new Uint8Array());
	delete writers[n];
	await writer.close().catch(() => {});
});
host.attach(3, (to, bytes) => writers[to]?.write(bytes).catch((e) => {
	if (to < 2) {
		say(`connection ${to}: ${e.message}`);
		process.exit(1);
	}
}));
listen(564, 0);
listen(1023, 1);
listen(1024);
