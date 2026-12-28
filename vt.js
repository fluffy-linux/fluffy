// vt.js: libghostty-vt (Ghostty's terminal core, MIT; ghostty-vt.wasm,
// the fluffy repository's package ghostty-vt, sw/ghostty-vt, byte for
// byte) as the console's terminal: the guest's bytes go in, and each frame
// comes out as rows of HTML (spans per style run), for the page to put in
// the DOM, where the browser's own selection and scrolling work.  No
// renderer of its own, no canvas: the page draws.
//
// History is the page's, not the library's: each frame, the rows that
// scrolled off the top since the last one (read with the render state's
// overscan, rows above the viewport) are handed out as finished rows, and
// the library's scrollback emptied (its byte limit set to 0 and back,
// which erases it).  So the library holds one screen, the DOM the rest.
//
// The library calls back through function pointers, which in wasm are
// indexes into its exported function table: a JS function goes there
// wrapped in a tiny module of our own (fns(), below).

const MAX_HISTORY = 5000;
// (The library keeps twice that between two frames: it prunes whole pages.)

// wasm functions that call the given JS functions: [params, hasResult, fn]
// each, all i32; one module, built here, of imports and their callers.
function fns(sigs) {
	const u = (n) => { const b = []; do { let x = n & 0x7f; n >>>= 7; if (n) x |= 0x80; b.push(x); } while (n); return b; };
	const str = (s) => [...u(s.length), ...[...s].map((c) => c.charCodeAt(0))];
	const sec = (id, items) => { const body = [...u(items.length), ...items.flat()]; return [id, ...u(body.length), ...body]; };
	const n = sigs.length;
	const types = sigs.map(([p, r]) => [0x60, ...u(p), ...Array(p).fill(0x7f), ...(r ? [1, 0x7f] : [0])]);
	const imports = sigs.map((_, i) => [...str("m"), ...str(`f${i}`), 0, ...u(i)]);
	const funcs = sigs.map((_, i) => u(i));
	const exports = sigs.map((_, i) => [...str(`g${i}`), 0, ...u(n + i)]);
	const code = sigs.map(([p], i) => {
		const b = [0, ...Array.from({ length: p }, (_, k) => [0x20, ...u(k)]).flat(), 0x10, ...u(i), 0x0b];
		return [...u(b.length), ...b];
	});
	const bytes = new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, ...sec(1, types), ...sec(2, imports), ...sec(3, funcs), ...sec(7, exports), ...sec(10, code)]);
	const inst = new WebAssembly.Instance(new WebAssembly.Module(bytes), { m: Object.fromEntries(sigs.map(([, , f], i) => [`f${i}`, f])) });
	return sigs.map((_, i) => inst.exports[`g${i}`]);
}

const esc = (s) => s.replace(/[&<>]/g, (c) => c === "&" ? "&amp;" : c === "<" ? "&lt;" : "&gt;");
const hex = (r, g, b) => `#${((r << 16) | (g << 8) | b).toString(16).padStart(6, "0")}`;

// The module, compiled once (from its URL, or its bytes): its exports and
// its type manifest (struct layouts, enum values: ghostty_type_json),
// which this reads offsets from.
export async function load(src) {
	const { instance } = typeof src === "string" ? await WebAssembly.instantiateStreaming(fetch(src), {}) : await WebAssembly.instantiate(src, {});
	const x = instance.exports;
	const mem = () => new DataView(x.memory.buffer);
	const u8 = () => new Uint8Array(x.memory.buffer);
	let p = x.ghostty_type_json(), end = p;
	while (u8()[end]) end++;
	const T = JSON.parse(new TextDecoder().decode(u8().subarray(p, end))).types;
	const V = (type, name) => T[type].values[name];
	return { newTerminal: (cols, rows, onReply) => new Vt({ x, mem, u8, T, V }, cols, rows, onReply) };
}

class Vt {
	constructor(m, cols, rows, onReply) {
		Object.assign(this, m);
		const { x, V } = this;
		this.cols = cols;
		this.rows = rows;
		// Scratch: out-parameters and small structs (4 KiB), and the input
		// buffer (grown as needed).
		this.s = x.ghostty_wasm_alloc(4096);
		this.inCap = 65536;
		this.inPtr = x.ghostty_wasm_alloc(this.inCap);
		const slot = x.ghostty_wasm_alloc_opaque();
		const handle = (r, what) => { if (r !== 0) throw new Error(`${what}: ${r}`); return x.ghostty_wasm_take_opaque(slot); };
		this.term = handle(x.ghostty_terminal_new(0, slot, cols, rows), "ghostty_terminal_new");
		this.rs = handle(x.ghostty_render_state_new(0, slot), "ghostty_render_state_new");
		this.it = handle(x.ghostty_render_state_row_iterator_new(0, slot), "row_iterator_new");
		this.cells = handle(x.ghostty_render_state_row_cells_new(0, slot), "row_cells_new");
		this.enc = handle(x.ghostty_key_encoder_new(0, slot), "key_encoder_new");
		this.ev = handle(x.ghostty_key_event_new(0, slot), "key_event_new");
		x.ghostty_wasm_free_opaque(slot);
		this.onReply = onReply;
		this.configure();
		// The render state captures the history rows above the viewport too.
		const d = this.mem();
		d.setUint16(this.s, MAX_HISTORY, true);
		d.setUint16(this.s + 2, 0, true);
		x.ghostty_render_state_set(this.rs, V("GhosttyRenderStateOption", "OVERSCAN"), this.s);
		// Cell bit fields, from the manifest.
		const b = this.T.GhosttyCell.bits;
		this.bits = Object.fromEntries(["content_tag", "content", "style_id", "wide"].map((k) => [k, [b[k].lsb, b[k].width]]));
		this.keyCodes = T_keys(this.T);
	}
	// The terminal's options: replies to the guest's queries (cursor
	// position, modes, ...) through WRITE_PTY; history unlimited in bytes,
	// up to MAX_HISTORY lines between two frames, emptied each frame
	// (frame()); a resize doesn't pull rows back out of it (they are the
	// page's by then); unfinished input kept, so that a snapshot can be
	// taken mid-sequence.
	configure() {
		const { x } = this;
		if (this.writePty === undefined) {
			const [f] = fns([[4, false, (_t, _u, ptr, len) => this.onReply(this.u8().slice(ptr, ptr + len))]]);
			const tab = x.__indirect_function_table;
			this.writePty = tab.grow(1);
			tab.set(this.writePty, f);
		}
		x.ghostty_terminal_set(this.term, this.opt("WRITE_PTY"), this.writePty);
		this.setSize("SCROLLBACK_MAX_BYTES", 0xffffffff);
		this.setSize("SCROLLBACK_MAX_LINES", 2 * MAX_HISTORY);
		this.setBool("RESIZE_PULL_SCROLLBACK", false);
		this.setSize("CONTINUATION_MAX_BYTES", 65536);
	}
	opt(name) { return this.V("GhosttyTerminalOption", name); }
	setSize(name, v) { this.mem().setUint32(this.s, v, true); this.x.ghostty_terminal_set(this.term, this.opt(name), this.s); }
	setBool(name, v) { this.mem().setUint8(this.s, v ? 1 : 0); this.x.ghostty_terminal_set(this.term, this.opt(name), this.s); }
	get(name, read) {
		const r = this.x.ghostty_terminal_get(this.term, this.V("GhosttyTerminalData", name), this.s);
		return r === 0 ? read(this.mem(), this.s) : undefined;
	}
	// The guest's bytes.
	write(bytes) {
		if (bytes.length > this.inCap) {
			this.x.ghostty_wasm_free(this.inPtr, this.inCap);
			this.inCap = bytes.length;
			this.inPtr = this.x.ghostty_wasm_alloc(this.inCap);
		}
		this.u8().set(bytes, this.inPtr);
		this.x.ghostty_terminal_vt_write(this.term, this.inPtr, bytes.length);
	}
	resize(cols, rows, cw, ch) {
		this.cols = cols;
		this.rows = rows;
		this.x.ghostty_terminal_resize(this.term, cols, rows, Math.round(cw), Math.round(ch));
	}
	get alternate() { return this.get("ACTIVE_SCREEN", (d, s) => d.getInt32(s, true)) === this.V("GhosttyTerminalScreen", "ALTERNATE"); }
	get historyRows() { return this.get("SCROLLBACK_ROWS", (d, s) => d.getUint32(s, true)); }

	// One frame: { history: [html...] (rows that left the screen, oldest
	// first), screen: [html | null...] (each viewport row, null: as it
	// was) }.  `all` redraws every row.
	frame(all = false) {
		const { x, V } = this;
		x.ghostty_render_state_update(this.rs, this.term);
		const d0 = this.mem();
		x.ghostty_render_state_get(this.rs, V("GhosttyRenderStateData", "DIRTY"), this.s);
		const full = all || d0.getInt32(this.s, true) === V("GhosttyRenderStateDirty", "FULL");
		// The cursor: on screen, where, visible.
		const C = this.T.GhosttyRenderStateCursor;
		const c = this.s + 64;
		d0.setUint32(c, C.size, true);
		x.ghostty_render_state_get(this.rs, V("GhosttyRenderStateData", "CURSOR"), c);
		const d1 = this.mem();
		const cursor = d1.getUint8(c + C.fields.viewport_has_value.offset) && d1.getUint8(c + C.fields.visible.offset)
			? [d1.getUint16(c + C.fields.viewport_x.offset, true), d1.getUint16(c + C.fields.viewport_y.offset, true)] : null;
		const cursorMoved = !this.lastCursor || !cursor || cursor[0] !== this.lastCursor[0] || cursor[1] !== this.lastCursor[1];
		const history = [], screen = new Array(this.rows).fill(null);
		x.ghostty_render_state_get(this.rs, V("GhosttyRenderStateData", "ROW_ITERATOR"), this.itSlot());
		const RD = (n) => V("GhosttyRenderStateRowData", n);
		while (x.ghostty_render_state_row_iterator_next(this.it)) {
			x.ghostty_render_state_row_get(this.it, RD("VIEWPORT_Y"), this.s);
			const y = this.mem().getInt32(this.s, true);
			if (y >= 0) {
				x.ghostty_render_state_row_get(this.it, RD("DIRTY"), this.s);
				const dirty = this.mem().getUint8(this.s);
				const cur = (cursor && cursor[1] === y) || (this.lastCursor && this.lastCursor[1] === y);
				if (!full && !dirty && !(cur && cursorMoved)) continue;
			}
			const html = this.row(cursor && cursor[1] === y ? cursor[0] : -1) + (this.wrapped() ? "\u2060" : "");
			if (y < 0) history.push(html);
			else if (y < this.rows) screen[y] = html;
		}
		this.lastCursor = cursor;
		x.ghostty_render_state_clean(this.rs);
		// The rows handed out: gone from the library.
		if (history.length || this.historyRows) {
			this.setSize("SCROLLBACK_MAX_BYTES", 0);
			this.setSize("SCROLLBACK_MAX_BYTES", 0xffffffff);
		}
		return { history, screen };
	}
	itSlot() {
		// ROW_ITERATOR writes into an existing iterator handle: its address.
		this.mem().setUint32(this.s + 8, this.it, true);
		return this.s + 8;
	}
	// Whether its line goes on in the next row: such a row ends with U+2060,
	// which shows nothing, so that a copy has the line whole (index.html).
	// (The row's bit 32, `wrap` in ghostty's src/terminal/page.zig: this
	// build is without ghostty_row_get, which would tell.)
	wrapped() {
		this.x.ghostty_render_state_row_get(this.it, this.V("GhosttyRenderStateRowData", "RAW"), this.s);
		return (this.mem().getUint32(this.s + 4, true) & 1) !== 0;
	}
	// The iterator's current row as HTML: runs of cells of one style, as
	// spans; a wide character in a span two cells wide; the cursor's cell
	// (column cx) a span of its own; trailing blanks left out.
	row(cx) {
		const { x, V } = this;
		const RD = (n) => V("GhosttyRenderStateRowData", n);
		const s = this.s;
		x.ghostty_render_state_row_get(this.it, RD("CELLS_RAW"), s);
		const d = this.mem();
		const ptr = d.getUint32(s, true), len = d.getUint32(s + 4, true);
		this.mem().setUint32(s + 8, this.cells, true);
		x.ghostty_render_state_row_get(this.it, RD("CELLS"), s + 8);
		// (A codepoint is the content's low 21 bits.)
		const [ctL, ctW] = this.bits.content_tag, [cL] = this.bits.content, [sL, sW] = this.bits.style_id, [wL, wW] = this.bits.wide;
		const field = (lo, hi, l, w) => {
			const v = l >= 32 ? hi >>> (l - 32) : l + w <= 32 ? lo >>> l : (lo >>> l) | (hi << (32 - l));
			return w >= 32 ? v >>> 0 : v & ((1 << w) - 1);
		};
		const GRAPHEME = V("GhosttyCellContentTag", "CODEPOINT_GRAPHEME"), WIDE = V("GhosttyCellWide", "WIDE"), TAIL = V("GhosttyCellWide", "SPACER_TAIL");
		const HEAD = V("GhosttyCellWide", "SPACER_HEAD");
		let out = "", run = "", runKey = null, runAttr = "";
		const parts = [];
		const flush = () => { if (run) parts.push([runAttr, run]); run = ""; };
		const cells32 = new Uint32Array(x.memory.buffer, ptr, len * 2);
		// The row's end: its last cell with text, style or colour (or the
		// cursor); the blank cells after it are skipped, not visited.
		let end = len;
		while (end > 0 && end - 1 !== cx) {
			const lo = cells32[2 * end - 2], hi = cells32[2 * end - 1];
			if (field(lo, hi, ctL, ctW) > GRAPHEME || field(lo, hi, cL, 21) || field(lo, hi, sL, sW)) break;
			end--;
		}
		for (let i = 0; i < end; i++) {
			const lo = cells32[2 * i], hi = cells32[2 * i + 1];
			const wide = field(lo, hi, wL, wW);
			if (wide === TAIL || wide === HEAD) continue;
			const tag = field(lo, hi, ctL, ctW);
			const style = field(lo, hi, sL, sW);
			let ch;
			if (tag <= GRAPHEME) {
				const cp = field(lo, hi, cL, 21);
				ch = cp ? (tag === GRAPHEME ? this.graphemes(i) : String.fromCodePoint(cp)) : " ";
			} else ch = " ";
			// The run's key: its style, or the cell's own background.
			const key = tag > GRAPHEME ? `b${lo >>> 0},${hi}` : style ? `s${style}` : "";
			const isCur = i === cx;
			if (key !== runKey || isCur || wide === WIDE || i === cx + 1 || runAttr.includes('class="w')) {
				flush();
				runKey = key;
				runAttr = key ? this.attrs(i) : "";
				if (wide === WIDE) runAttr = addClass(runAttr, "w");
				if (isCur) runAttr = addClass(runAttr, "c");
			}
			run += ch;
		}
		flush();
		// Trailing blanks of the default style dropped (copied text has none).
		while (parts.length && !parts[parts.length - 1][0] && /^ *$/.test(parts[parts.length - 1][1])) parts.pop();
		if (parts.length && !parts[parts.length - 1][0]) parts[parts.length - 1][1] = parts[parts.length - 1][1].replace(/ +$/, "");
		for (const [a, t] of parts) out += a ? `<span${a}>${esc(t)}</span>` : esc(t);
		return out;
	}
	graphemes(i) {
		const { x, V } = this, s = this.s + 256;
		x.ghostty_render_state_row_cells_select(this.cells, i);
		const buf = s + 16;
		const d = this.mem();
		d.setUint32(s, buf, true);
		d.setUint32(s + 4, 16, true);
		x.ghostty_render_state_row_cells_get(this.cells, V("GhosttyRenderStateRowCellsData", "GRAPHEMES_BUF"), s);
		const d2 = this.mem(), n = Math.min(16, d2.getUint32(s + 8, true));
		let t = "";
		for (let k = 0; k < n; k++) t += String.fromCodePoint(d2.getUint32(buf + 4 * k, true));
		return t;
	}
	// A cell's look as span attributes: classes for bold, italic, faint,
	// underline, strikethrough, inverse...; its colours inline.
	attrs(i) {
		const { x, V } = this, s = this.s + 512;
		x.ghostty_render_state_row_cells_select(this.cells, i);
		const CD = (n) => V("GhosttyRenderStateRowCellsData", n);
		x.ghostty_render_state_row_cells_get(this.cells, CD("STYLE"), s);
		const fgR = x.ghostty_render_state_row_cells_get(this.cells, CD("FG_COLOR"), s + 32);
		const bgR = x.ghostty_render_state_row_cells_get(this.cells, CD("BG_COLOR"), s + 40);
		const d = this.mem();
		const F = this.T.GhosttyStyle.fields, B = this.T.GhosttyStyleFlags.bits;
		const flags = d.getUint16(s + F.flags.offset, true);
		const bit = (n) => (flags >> B[n].lsb) & ((1 << B[n].width) - 1);
		const cls = [];
		if (bit("bold")) cls.push("B");
		if (bit("italic")) cls.push("I");
		if (bit("faint")) cls.push("F");
		const ul = bit("underline");
		if (ul) cls.push(["", "U", "U2", "U3", "U4", "U5"][ul] ?? "U");
		if (bit("strikethrough")) cls.push("S");
		if (bit("overline")) cls.push("O");
		if (bit("invisible")) cls.push("H");
		let fg = fgR === 0 ? hex(d.getUint8(s + 32), d.getUint8(s + 33), d.getUint8(s + 34)) : null;
		let bg = bgR === 0 ? hex(d.getUint8(s + 40), d.getUint8(s + 41), d.getUint8(s + 42)) : null;
		if (bit("inverse")) [fg, bg] = [bg ?? "var(--bg)", fg ?? "var(--fg)"];
		const st = (fg ? `color:${fg};` : "") + (bg ? `background:${bg};` : "");
		return (cls.length ? ` class="${cls.join(" ")}"` : "") + (st ? ` style="${st}"` : "");
	}

	// Text pasted, as the guest's terminal would send it: between marks if
	// the program asked for them (a shell runs nothing of it before Enter
	// then), else its line ends as Enter; control characters are blanks.
	encodePaste(text) {
		const { x, V } = this, s = this.s, bytes = new TextEncoder().encode(text.replace(/\r\n?/g, "\n"));
		if (!bytes.length) return "";
		const d = this.mem();
		d.setUint16(s, 2004, true); // (bracketed paste, a DEC private mode)
		d.setUint8(s + 2, 0);
		x.ghostty_terminal_get(this.term, V("GhosttyTerminalData", "MODE"), s);
		const marks = this.mem().getUint8(s + 2), cap = bytes.length + 64;
		const ptr = x.ghostty_wasm_alloc(bytes.length + cap), out = ptr + bytes.length;
		this.u8().set(bytes, ptr);
		const r = x.ghostty_paste_encode(ptr, bytes.length, marks, out, cap, s);
		const text2 = r === 0 ? new TextDecoder().decode(this.u8().slice(out, out + this.mem().getUint32(s, true))) : "";
		x.ghostty_wasm_free(ptr, bytes.length + cap);
		return text2;
	}

	// A key as the guest's terminal would send it, following its modes
	// (cursor keys, keypad, Kitty keyboard...): code, KeyboardEvent.code's
	// name ("ArrowUp", "KeyC"); text, what it types (or ""); mods,
	// {ctrl, alt, shift, meta}.  "" when the key sends nothing, null for a
	// key the encoder doesn't know.
	encodeKey(code, text, mods) {
		const { x, V } = this;
		const key = this.keyCodes(code);
		if (key === undefined) return null;
		x.ghostty_key_encoder_set_from_terminal(this.enc, this.term);
		x.ghostty_key_event_set_action(this.ev, V("GhosttyKeyAction", "PRESS"));
		x.ghostty_key_event_set_key(this.ev, key);
		x.ghostty_key_event_set_mods(this.ev, (mods.shift ? 1 : 0) | (mods.ctrl ? 2 : 0) | (mods.alt ? 4 : 0) | (mods.meta ? 8 : 0));
		const s = this.s + 1024, str = s + 16, out = s + 64;
		const bytes = new TextEncoder().encode(text);
		this.u8().set(bytes, str);
		const d = this.mem();
		d.setUint32(s, str, true);
		d.setUint32(s + 4, bytes.length, true);
		x.ghostty_key_event_set_utf8(this.ev, s);
		const base = text.length === 1 ? text.toLowerCase().codePointAt(0) : 0;
		x.ghostty_key_event_set_unshifted_codepoint(this.ev, base);
		const r = x.ghostty_key_encoder_encode(this.enc, this.ev, out, 128, s + 8);
		if (r !== 0) return null;
		return new TextDecoder().decode(this.u8().slice(out, out + this.mem().getUint32(s + 8, true)));
	}
	// The terminal as bytes (ghostty's snapshot), and back.
	snapshot() {
		const { x } = this, s = this.s + 2048;
		if (x.ghostty_snapshot_encode_alloc(this.term, 0, s, s + 4) !== 0) return null;
		const d = this.mem(), ptr = d.getUint32(s, true), len = d.getUint32(s + 4, true);
		const bytes = this.u8().slice(ptr, ptr + len);
		x.ghostty_free(0, ptr, len);
		return bytes;
	}
	restore(bytes) {
		const { x } = this;
		const ptr = x.ghostty_wasm_alloc(bytes.length);
		this.u8().set(bytes, ptr);
		const slot = x.ghostty_wasm_alloc_opaque();
		let r = x.ghostty_snapshot_decoder_new_buf(0, slot, ptr, bytes.length);
		if (r !== 0) throw new Error(`snapshot decoder: ${r}`);
		const dec = x.ghostty_wasm_take_opaque(slot);
		r = x.ghostty_snapshot_decoder_decode(dec, slot);
		x.ghostty_snapshot_decoder_free(dec);
		x.ghostty_wasm_free(ptr, bytes.length);
		if (r !== 0) throw new Error(`snapshot decode: ${r}`);
		const term = x.ghostty_wasm_take_opaque(slot);
		x.ghostty_wasm_free_opaque(slot);
		// The restored terminal takes the old one's place, with its options.
		x.ghostty_terminal_free(this.term);
		this.term = term;
		this.configure();
		return this;
	}
}

const addClass = (a, c) => a.includes('class="') ? a.replace('class="', `class="${c} `) : ` class="${c}"${a}`;

// KeyboardEvent.code -> GhosttyKey: "ArrowUp" ARROW_UP, "KeyC" C,
// "Digit1" DIGIT_1, "Numpad1" NUMPAD_1, "F5" F5.
function T_keys(T) {
	const vals = T.GhosttyKey.values;
	return (code) => {
		const name = /^F\d+$/.test(code) ? code : code.replace(/^Key/, "").replace(/([a-z])([A-Z0-9])/g, "$1_$2").toUpperCase();
		return vals[name];
	};
}
