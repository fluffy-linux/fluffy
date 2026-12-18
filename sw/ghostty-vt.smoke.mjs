// ghostty-vt.smoke.mjs WASM: libghostty-vt's WebAssembly module as the
// page's console uses it (vt.js, on the fluffy repo's branch pages),
// under Node: every export the page calls is there; the type manifest
// (ghostty_type_json) has the layouts and values it reads; a terminal
// takes VT input and answers a query through its WRITE_PTY callback (a
// JS function in the module's table, as the page puts it there); the
// render state gives the rows that scrolled off (overscan above) and the
// screen's, cells decoded from CELLS_RAW by the manifest's bit fields,
// styles and colours resolved; the scrollback empties (its byte limit 0
// and back); the key encoder follows the terminal's modes; a snapshot
// restores.  Any failure throws (node exits 1).
import { readFileSync } from "node:fs";
import assert from "node:assert/strict";

const bytes = readFileSync(process.argv[2]);
const { instance } = await WebAssembly.instantiate(bytes, {});
const x = instance.exports;

// The page's calls (vt.js), every one an export.
for (const name of ["ghostty_type_json", "ghostty_wasm_alloc", "ghostty_wasm_free", "ghostty_wasm_alloc_opaque",
	"ghostty_wasm_free_opaque", "ghostty_wasm_take_opaque", "ghostty_free", "ghostty_terminal_new", "ghostty_terminal_free",
	"ghostty_terminal_set", "ghostty_terminal_get", "ghostty_terminal_vt_write", "ghostty_terminal_resize",
	"ghostty_render_state_new", "ghostty_render_state_set", "ghostty_render_state_get", "ghostty_render_state_update",
	"ghostty_render_state_clean", "ghostty_render_state_row_iterator_new", "ghostty_render_state_row_iterator_next",
	"ghostty_render_state_row_get", "ghostty_render_state_row_cells_new", "ghostty_render_state_row_cells_select",
	"ghostty_render_state_row_cells_get", "ghostty_key_encoder_new", "ghostty_key_encoder_set_from_terminal",
	"ghostty_key_encoder_encode", "ghostty_key_event_new", "ghostty_key_event_set_action", "ghostty_key_event_set_key",
	"ghostty_key_event_set_mods", "ghostty_key_event_set_utf8", "ghostty_key_event_set_unshifted_codepoint",
	"ghostty_snapshot_encode_alloc", "ghostty_snapshot_decoder_new_buf", "ghostty_snapshot_decoder_decode",
	"ghostty_snapshot_decoder_free"])
	assert.equal(typeof x[name], "function", `export ${name}`);
assert.ok(x.memory instanceof WebAssembly.Memory && x.__indirect_function_table instanceof WebAssembly.Table);

const u8 = () => new Uint8Array(x.memory.buffer);
const dv = () => new DataView(x.memory.buffer);
let end = x.ghostty_type_json();
const start = end;
while (u8()[end]) end++;
const T = JSON.parse(new TextDecoder().decode(u8().subarray(start, end))).types;
const V = (type, name) => { const v = T[type].values[name]; assert.notEqual(v, undefined, `${type}.${name}`); return v; };
const opt = (n) => V("GhosttyTerminalOption", n);
const data = (n) => V("GhosttyTerminalData", n);

const s = x.ghostty_wasm_alloc(4096);
const slot = x.ghostty_wasm_alloc_opaque();
const handle = (r, what) => { assert.equal(r, 0, what); return x.ghostty_wasm_take_opaque(slot); };
const COLS = 20, ROWS = 4;
let term = handle(x.ghostty_terminal_new(0, slot, COLS, ROWS), "terminal_new");
const rs = handle(x.ghostty_render_state_new(0, slot), "render_state_new");
const it = handle(x.ghostty_render_state_row_iterator_new(0, slot), "row_iterator_new");
const cells = handle(x.ghostty_render_state_row_cells_new(0, slot), "row_cells_new");
const enc = handle(x.ghostty_key_encoder_new(0, slot), "key_encoder_new");
const ev = handle(x.ghostty_key_event_new(0, slot), "key_event_new");

// WRITE_PTY: a wasm function calling ours (a module of an import and its
// caller), in a new slot of the table.
const replies = [];
const caller = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
	0, 97, 115, 109, 1, 0, 0, 0, 1, 8, 1, 96, 4, 127, 127, 127, 127, 0, 2, 7, 1, 1, 109, 1, 102, 0, 0, 3, 2, 1, 0,
	7, 5, 1, 1, 103, 0, 1, 10, 14, 1, 12, 0, 32, 0, 32, 1, 32, 2, 32, 3, 16, 0, 11])),
{ m: { f: (_t, _u, p, n) => replies.push(new TextDecoder().decode(u8().slice(p, p + n))) } }).exports.g;
const tab = x.__indirect_function_table;
const writePty = tab.grow(1);
tab.set(writePty, caller);
const setSize = (n, v) => { dv().setUint32(s, v, true); assert.equal(x.ghostty_terminal_set(term, opt(n), s), 0, n); };
const configure = () => {
	assert.equal(x.ghostty_terminal_set(term, opt("WRITE_PTY"), writePty), 0, "WRITE_PTY");
	setSize("SCROLLBACK_MAX_BYTES", 0xffffffff);
	setSize("CONTINUATION_MAX_BYTES", 65536);
};
configure();
dv().setUint16(s, 100, true);
dv().setUint16(s + 2, 0, true);
assert.equal(x.ghostty_render_state_set(rs, V("GhosttyRenderStateOption", "OVERSCAN"), s), 0, "OVERSCAN");

const inp = x.ghostty_wasm_alloc(65536);
const write = (str) => { const b = new TextEncoder().encode(str); u8().set(b, inp); x.ghostty_terminal_vt_write(term, inp, b.length); };
const get32 = (n) => { assert.equal(x.ghostty_terminal_get(term, data(n), s), 0, n); return dv().getUint32(s, true); };

// Rows: [viewport y, text (wide spacer tails left out), [style flags, fg]
// of the first styled cell].
const B = T.GhosttyCell.bits;
const field = (lo, hi, k) => {
	const { lsb, width } = B[k];
	const v = lsb >= 32 ? hi >>> (lsb - 32) : lsb + width <= 32 ? lo >>> lsb : (lo >>> lsb) | (hi << (32 - lsb));
	return v & ((1 << width) - 1);
};
const RD = (n) => V("GhosttyRenderStateRowData", n), CD = (n) => V("GhosttyRenderStateRowCellsData", n);
function frame() {
	assert.equal(x.ghostty_render_state_update(rs, term), 0, "update");
	dv().setUint32(s + 8, it, true);
	x.ghostty_render_state_get(rs, V("GhosttyRenderStateData", "ROW_ITERATOR"), s + 8);
	const rows = [];
	while (x.ghostty_render_state_row_iterator_next(it)) {
		x.ghostty_render_state_row_get(it, RD("VIEWPORT_Y"), s);
		const y = dv().getInt32(s, true);
		x.ghostty_render_state_row_get(it, RD("CELLS_RAW"), s);
		const ptr = dv().getUint32(s, true), len = dv().getUint32(s + 4, true);
		dv().setUint32(s + 8, cells, true);
		x.ghostty_render_state_row_get(it, RD("CELLS"), s + 8);
		const raw = new Uint32Array(x.memory.buffer, ptr, len * 2);
		let text = "", styled = null;
		for (let i = 0; i < len; i++) {
			const lo = raw[2 * i], hi = raw[2 * i + 1];
			if (field(lo, hi, "wide") === V("GhosttyCellWide", "SPACER_TAIL")) continue;
			const cp = field(lo, hi, "content_tag") === V("GhosttyCellContentTag", "CODEPOINT") ? field(lo, hi, "content") & 0x1fffff : 0;
			text += cp ? String.fromCodePoint(cp) : " ";
			if (!styled && field(lo, hi, "style_id")) {
				x.ghostty_render_state_row_cells_select(cells, i);
				assert.equal(x.ghostty_render_state_row_cells_get(cells, CD("STYLE"), s + 64), 0, "STYLE");
				const flags = dv().getUint16(s + 64 + T.GhosttyStyle.fields.flags.offset, true);
				const fg = x.ghostty_render_state_row_cells_get(cells, CD("FG_COLOR"), s + 96) === 0
					? [0, 1, 2].map((k) => u8()[s + 96 + k]) : null;
				styled = [flags, fg];
			}
		}
		rows.push([y, text.trimEnd(), styled]);
	}
	x.ghostty_render_state_clean(rs);
	return rows;
}

write("\x1b[1;38;5;208mbold\x1b[0m\r\n\x1b[38;2;10;20;30mtrue\x1b[0m\r\n中x");
let rows = frame();
const bold = 1 << T.GhosttyStyleFlags.bits.bold.lsb;
assert.deepEqual(rows.map((r) => r.slice(0, 2)), [[0, "bold"], [1, "true"], [2, "中x"], [3, ""]]);
assert.deepEqual(rows[0][2], [bold, [0xff, 0x87, 0x00]], "256-colour bold");
assert.deepEqual(rows[1][2], [0, [10, 20, 30]], "truecolour");

write("\x1b[6n");
// (Row 3, column 4: 中 is two cells wide.)
assert.deepEqual(replies, ["\x1b[3;4R"], "DSR 6n answered through WRITE_PTY");

// Rows scrolled off: above the viewport (overscan), oldest first; then the
// scrollback emptied by its byte limit.
write("\r\na\r\nb\r\nc");
rows = frame();
assert.deepEqual(rows.filter((r) => r[0] < 0).map((r) => r[1]), ["bold", "true"]);
assert.equal(get32("SCROLLBACK_ROWS"), 2);
setSize("SCROLLBACK_MAX_BYTES", 0);
setSize("SCROLLBACK_MAX_BYTES", 0xffffffff);
assert.equal(get32("SCROLLBACK_ROWS"), 0, "scrollback emptied");
assert.deepEqual(frame().map((r) => r[1]), ["中x", "a", "b", "c"]);

// Keys, as the terminal's modes say.
function key(code, text, mods) {
	x.ghostty_key_encoder_set_from_terminal(enc, term);
	x.ghostty_key_event_set_action(ev, V("GhosttyKeyAction", "PRESS"));
	x.ghostty_key_event_set_key(ev, V("GhosttyKey", code));
	x.ghostty_key_event_set_mods(ev, mods);
	const b = new TextEncoder().encode(text);
	u8().set(b, s + 1040);
	dv().setUint32(s + 1024, s + 1040, true);
	dv().setUint32(s + 1028, b.length, true);
	x.ghostty_key_event_set_utf8(ev, s + 1024);
	x.ghostty_key_event_set_unshifted_codepoint(ev, text ? text.codePointAt(0) : 0);
	assert.equal(x.ghostty_key_encoder_encode(enc, ev, s + 1100, 128, s + 1032), 0, `encode ${code}`);
	return new TextDecoder().decode(u8().slice(s + 1100, s + 1100 + dv().getUint32(s + 1032, true)));
}
assert.equal(key("ARROW_UP", "", 0), "\x1b[A");
assert.equal(key("F5", "", 0), "\x1b[15~");
assert.equal(key("C", "c", 2), "\x03", "Ctrl+c");
assert.equal(key("ARROW_LEFT", "", 2), "\x1b[1;5D", "Ctrl+←");
write("\x1b[?1h");
assert.equal(key("ARROW_UP", "", 0), "\x1bOA", "application cursor keys");

// The alternate screen, a resize, and a snapshot that restores the screen.
write("\x1b[?1049h\x1b[Halt");
assert.equal(get32("ACTIVE_SCREEN"), V("GhosttyTerminalScreen", "ALTERNATE"));
write("\x1b[?1049l");
assert.equal(x.ghostty_terminal_resize(term, 30, 5, 8, 16), 0, "resize");
const before = frame().map((r) => r[1]);
assert.equal(x.ghostty_snapshot_encode_alloc(term, 0, s, s + 4), 0, "snapshot");
const sp = dv().getUint32(s, true), sn = dv().getUint32(s + 4, true);
const snap = u8().slice(sp, sp + sn);
x.ghostty_free(0, sp, sn);
x.ghostty_terminal_free(term);
const buf = x.ghostty_wasm_alloc(snap.length);
u8().set(snap, buf);
const dec = handle(x.ghostty_snapshot_decoder_new_buf(0, slot, buf, snap.length), "decoder");
assert.equal(x.ghostty_snapshot_decoder_decode(dec, slot), 0, "decode");
term = x.ghostty_wasm_take_opaque(slot);
x.ghostty_snapshot_decoder_free(dec);
configure();
assert.deepEqual(frame().map((r) => r[1]), before, "restored");
console.log(`ghostty-vt.smoke: ok (${bytes.length} bytes)`);
