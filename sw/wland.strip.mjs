// wland.strip.mjs LIB OUT: wland's browser side (LIB, its lib/, TypeScript)
// as plain JavaScript modules in OUT, by Node's own type stripping, with
// no bundler and no npm package: sw/wland's MAKE runs it, with Fluffy's
// node.  As sw/unkernel.sdk.mjs does Unkernel's SDK (why, there), but only
// what the page loads: client.ts (createWland) and every module it
// imports, found by following them; lib/ holds the server's and the CLI's
// too, which import Node's.
//
// A module that needs a real transform (an enum, a parameter property)
// makes stripTypeScriptTypes throw; an import of anything but a module of
// lib/'s own is an error here, since a browser couldn't load it.
import fs from "node:fs";
import path from "node:path";
import { stripTypeScriptTypes } from "node:module";

const [lib, out] = process.argv.slice(2);
if (!lib || !out) {
	console.error("usage: node wland.strip.mjs LIB OUT");
	process.exit(2);
}

// A module's name in quotes, where one is imported: after "from", in
// import(...), after a bare import.  (Lines of comments, which show how a
// caller imports wland, are left alone.)
const NAMED = /(\bfrom\s*|\bimport\s*\(\s*|\bimport\s+)(["'])([^"'\n]+)\2/g;
const COMMENT = /^\s*(\/\/|\/\*|\*)/;

fs.mkdirSync(out, { recursive: true });
const seen = new Set();
const visit = (name) => {
	if (seen.has(name))
		return;
	seen.add(name);
	const code = stripTypeScriptTypes(fs.readFileSync(path.join(lib, `${name}.ts`), "utf8"), { mode: "strip" });
	const js = code.split("\n").map((line) => COMMENT.test(line) ? line : line.replace(NAMED, (_m, before, q, spec) => {
		const own = spec.match(/^\.\/([^/]+)\.ts$/);
		if (!own)
			throw new Error(`${name}.ts imports "${spec}": not a module of wland's own`);
		visit(own[1]);
		return `${before}${q}./${own[1]}.js${q}`;
	})).join("\n");
	fs.writeFileSync(path.join(out, `${name}.js`), js);
};
visit("client");
console.log(`wland.strip.mjs: ${seen.size} modules stripped into ${out}: ${[...seen].sort().join(" ")}`);
