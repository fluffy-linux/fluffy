// unkernel.sdk.mjs SRC OUT: Unkernel's SDK (SRC/js, TypeScript) as plain
// JavaScript modules in OUT, by Node's own type stripping, with no
// bundler and no npm package: sw/unkernel's MAKE runs it, with Fluffy's
// node, for the package unkernel-sdk.
//
// A short cut, and a divergence from upstream (NOTES, "Unkernel's SDK:
// the short route"): upstream's build (build.config.ts, obuild on
// rolldown) bundles js/node.ts, js/web.ts and js/cli.ts into three
// minified files, inlines each worker into the module that starts it,
// shakes out what no entry uses, and checks the result.  Here every
// js/**/*.ts is one .js of the same path, its types blanked out
// (module.stripTypeScriptTypes, which keeps every line and column where
// it was), its relative specifiers' ".ts" made ".js", and each worker a
// file of its own, started by its URL as from upstream's sources (Vite's
// way): new Worker(new URL("./web-worker-entry.js", import.meta.url),
// { type: "module" }).  So a page loads many small modules, not one, and
// all of them, used or not.
//
// Only what can be stripped is taken: a .ts that needs a real transform
// (an enum, a namespace, a parameter property: syntax with run-time
// meaning) makes stripTypeScriptTypes throw, and this fails, naming it.
//
// What the type stripping leaves of a specifier is rewritten only where a
// module is named: after "from", in import(...), after a bare import, and
// in new URL(..., import.meta.url); every relative ".ts" left anywhere
// else in the output is an error, so none is missed.
import fs from "node:fs";
import path from "node:path";
import { stripTypeScriptTypes } from "node:module";

const [src, out] = process.argv.slice(2);
if (!src || !out) {
	console.error("usage: node unkernel.sdk.mjs SRC OUT");
	process.exit(2);
}

// A relative specifier ending in .ts, in quotes, where a module is named:
// group 1 what comes before it, group 2 the quote, group 3 the path
// without ".ts".
const NAMED = /(\bfrom\s*|\bimport\s*\(\s*(?:\/\*[^*]*\*\/\s*)?|\bimport\s+|\bnew\s+URL\(\s*)(["'])(\.\.?\/[^"'\n]*?)\.ts\2/g;
// Any relative ".ts" specifier-like string left after the rewrite.
const LEFT = /(["'])\.\.?\/[^"'\n]*?\.ts\1/;

let files = 0;
const walk = (dir) => {
	for (const e of fs.readdirSync(path.join(src, dir), { withFileTypes: true })) {
		const rel = path.join(dir, e.name);
		if (e.isDirectory()) {
			walk(rel);
			continue;
		}
		// Declarations only (jspi.d.ts): nothing to run.
		if (!e.isFile() || !e.name.endsWith(".ts") || e.name.endsWith(".d.ts"))
			continue;
		let code;
		try {
			code = stripTypeScriptTypes(fs.readFileSync(path.join(src, rel), "utf8"), { mode: "strip" });
		} catch (err) {
			throw new Error(`${rel}: cannot be type-stripped (${err.code ?? err.name}: ${err.message.split("\n")[0]})`);
		}
		code = code.replace(NAMED, (_m, before, q, p) => `${before}${q}${p}.js${q}`);
		const left = code.match(LEFT);
		if (left)
			throw new Error(`${rel}: a relative .ts left where no module is named: ${left[0]}`);
		const dst = path.join(out, rel.replace(/\.ts$/, ".js"));
		fs.mkdirSync(path.dirname(dst), { recursive: true });
		fs.writeFileSync(dst, code);
		files++;
	}
};
walk("js");

// One of build.config.ts's checks, kept: the web entry, and every module
// it imports (statically or not), imports no Node built-in and no
// package, only modules of its own, each there.  (Read from its lines
// of code: a comment's line, starting //, /* or *, shows how a caller
// imports the SDK, as "unkernel".)
const seen = new Set();
const visit = (file) => {
	if (seen.has(file))
		return;
	seen.add(file);
	if (!fs.existsSync(file))
		throw new Error(`${path.relative(out, file)} is imported by the web entry's modules, and isn't there`);
	const code = fs.readFileSync(file, "utf8").split("\n").filter((l) => !/^\s*(\/\/|\/\*|\*)/.test(l)).join("\n");
	for (const m of code.matchAll(/(?:(?<![\w"'.$])from\s*|\bimport\s*\(\s*|\bimport\s+)(["'])([^"'\n]+)\1/g)) {
		if (!m[2].startsWith("."))
			throw new Error(`${path.relative(out, file)} imports "${m[2]}": the web entry must import nothing but its own modules`);
		visit(path.resolve(path.dirname(file), m[2]));
	}
};
visit(path.resolve(out, "js/web.js"));

// The modules are ES modules: on Node a .js is one only under a
// package.json saying so (the workers it starts by file name too); a
// browser takes the page's word (type="module").  The name and version
// are upstream's (package.json), which js/node/distro-fetch.ts reads at
// the package's root, new URL("..", import.meta.url).
const pkg = JSON.parse(fs.readFileSync(path.join(src, "package.json"), "utf8"));
fs.writeFileSync(path.join(out, "package.json"),
	JSON.stringify({ name: pkg.name, version: pkg.version, license: pkg.license, type: "module" }, null, "\t") + "\n");
console.log(`unkernel.sdk.mjs: ${files} modules stripped into ${out}`);
