// node test/sw.mjs: sw.js's cache opens every time in Chrome, also when the
// garbage collector comes between its steps (kept, in sw.js).  Chrome's
// fault, which no error tells of: the call just never ends.  CHROME=path.
import { spawn } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import http from "node:http";
import { tmpdir } from "node:os";
import path from "node:path";

const N = 100;
const site = http.createServer((q, r) => {
	r.setHeader("content-type", q.url === "/sw.js" ? "text/javascript" : "text/html");
	r.end(q.url === "/sw.js" ? readFileSync(new URL("../sw.js", import.meta.url)) : "<!doctype html>");
});
await new Promise((ok) => site.listen(0, "127.0.0.1", ok));
const dir = mkdtempSync(path.join(tmpdir(), "sw-test-"));
const chrome = spawn(process.env.CHROME ?? "google-chrome", ["--headless=new", "--no-first-run", `--user-data-dir=${dir}`, "--remote-debugging-port=0", "--js-flags=--expose-gc", "about:blank"], { stdio: ["ignore", "ignore", "pipe"] });
let failed = 1;
try {
	const url = await new Promise((ok, no) => {
		let said = "";
		chrome.stderr.on("data", (d) => { said += d; const m = /listening on (ws:\S+)/.exec(said); if (m) ok(m[1]); });
		chrome.on("exit", () => no(new Error(`Chrome ended: ${said}`)));
		chrome.on("error", no);
	});
	const ws = new WebSocket(url), waiting = new Map();
	await new Promise((ok) => { ws.onopen = ok; });
	ws.onmessage = ({ data }) => { const m = JSON.parse(data); waiting.get(m.id)?.(m); };
	let id = 0;
	const cdp = (method, params, sessionId) => new Promise((ok, no) => {
		waiting.set(++id, (m) => m.error ? no(new Error(`${method}: ${m.error.message}`)) : ok(m.result));
		ws.send(JSON.stringify({ id, method, params, sessionId }));
	});
	const attached = async (targetId) => (await cdp("Target.attachToTarget", { targetId, flatten: true })).sessionId;
	const run = async (expression, session) => {
		const r = await cdp("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true }, session);
		if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
		return r.result.value;
	};
	const page = await attached((await cdp("Target.createTarget", { url: `http://127.0.0.1:${site.address().port}/` })).targetId);
	await run("navigator.serviceWorker.register('/sw.js').then(() => navigator.serviceWorker.ready).then(() => true)", page);
	const worker = await attached((await cdp("Target.getTargets")).targetInfos.find((t) => t.type === "service_worker").targetId);
	const ended = await run(`(async () => {
		let ended = 0;
		for (let i = 0; i < ${N}; i += 10) {
			for (let k = 0; k < 10; k++) void kept().then(() => ended++);
			for (let k = 0; k < 4; k++) {
				await new Promise((later) => setTimeout(later, 0));
				await gc({ type: "major", execution: "async" });
			}
		}
		for (let i = 0; i < 100 && ended < ${N}; i++) await new Promise((later) => setTimeout(later, 50));
		return ended;
	})()`, worker);
	console.log(`sw.js's cache opened ${ended} of ${N} times`);
	failed = ended === N ? 0 : 1;
} finally {
	chrome.kill();
	await new Promise((ok) => chrome.exitCode !== null || chrome.signalCode ? ok() : chrome.on("exit", ok));
	rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
	site.close();
}
process.exit(failed);
