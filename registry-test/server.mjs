// registry-test/server.mjs DIR: registry-test.sh's OCI registry, on 127.0.0.1,
// on a port the kernel picks (written to DIR/port once it listens), TLS by
// DIR/cert.pem and DIR/key.pem,
// read-only: GET /token (a new token each time), /v2/REPO/manifests/REF
// (DIR/manifests/REPO/REF), /v2/REPO/blobs/sha256:SUM (DIR/blobs/SUM).
// Faults, by DIR/faults.json {SUM: kind} and by repository name:
// flaky (503 once), cut (half the body, then the connection dropped;
// a Range answered 206), norange (cut, then a Range answered 200 whole:
// curl's 33), always500, bad (served as is: not its sum); repository
// "renew" answers 401 to its first token's requests, "noauth" has no token,
// "crlftoken" a token holding a CR and an LF.
// Each request goes in DIR/server.log.  Test only: it serves what is in
// DIR, to whoever asks on 127.0.0.1.
import https from "node:https";
import fs from "node:fs";
import path from "node:path";
const [dir] = process.argv.slice(2);
const faults = JSON.parse(fs.readFileSync(path.join(dir, "faults.json"), "utf8"));
const seen = {};
let tokens = 0;
const log = (m) => fs.appendFileSync(path.join(dir, "server.log"), m + "\n");
const server = https.createServer({ key: fs.readFileSync(path.join(dir, "key.pem")), cert: fs.readFileSync(path.join(dir, "cert.pem")) }, (req, res) => {
	const u = new URL(req.url, "https://x");
	log(`${req.method} ${u.pathname}${u.search} ${req.headers.range ?? ""} ${req.headers.authorization ?? ""}`);
	if (u.pathname === "/token") {
		const repo = (u.searchParams.get("scope") ?? "").split(":")[1];
		if (repo === "noauth") { res.writeHead(500); return res.end("no"); }
		if (repo === "crlftoken") { res.writeHead(200, { "content-type": "application/json" }); return res.end('{"token":"T9\r\nX-Injected: 1"}'); }
		tokens++;
		res.writeHead(200, { "content-type": "application/json" });
		return res.end(JSON.stringify({ token: `T${tokens}` }));
	}
	const m = u.pathname.match(/^\/v2\/(.+)\/(manifests|blobs)\/(.+)$/);
	if (!m) { res.writeHead(404); return res.end(); }
	const [, repo, kind, ref] = m;
	const auth = req.headers.authorization ?? "";
	if (!auth.startsWith("Bearer T") || (repo === "renew" && auth === "Bearer T1")) { res.writeHead(401); return res.end("unauthorized"); }
	if (kind === "manifests") {
		const f = path.join(dir, "manifests", repo, ref.replace(":", "_"));
		if (fs.existsSync(f + ".500")) { res.writeHead(500); return res.end("err"); }
		if (!fs.existsSync(f)) { res.writeHead(404); return res.end("{}"); }
		res.writeHead(200, { "content-type": "application/json" });
		return res.end(fs.readFileSync(f));
	}
	const sum = ref.replace(/^sha256:/, "");
	const f = path.join(dir, "blobs", sum);
	if (!fs.existsSync(f)) { res.writeHead(404); return res.end(); }
	const body = fs.readFileSync(f), fault = faults[sum], n = (seen[sum] = (seen[sum] ?? 0) + 1);
	if (fault === "always500" || (fault === "flaky" && n === 1)) { res.writeHead(503); return res.end("later"); }
	if ((fault === "cut" || fault === "norange") && n === 1) {
		res.writeHead(200, { "content-length": body.length });
		res.write(body.subarray(0, body.length >> 1));
		return setTimeout(() => req.socket.destroy(), 50);
	}
	const r = req.headers.range?.match(/^bytes=(\d+)-$/);
	if (r && fault !== "norange") {
		const from = Number(r[1]);
		res.writeHead(206, { "content-length": body.length - from, "content-range": `bytes ${from}-${body.length - 1}/${body.length}` });
		return res.end(body.subarray(from));
	}
	res.writeHead(200, { "content-length": body.length });
	res.end(body);
});
server.listen(0, "127.0.0.1", () => {
	const port = server.address().port;
	log(`listening ${port}`);
	fs.writeFileSync(path.join(dir, "port.new"), `${port}\n`);
	fs.renameSync(path.join(dir, "port.new"), path.join(dir, "port"));
});
