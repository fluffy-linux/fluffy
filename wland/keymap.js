// What a keymap means to the client side: which key and level types a
// character (input.ts's on-screen keyboard fixes, headless type()), which
// keys are modifiers (the core's modifier state, wland_set_keymap), and the
// key that selects level 3 (AltGr). Read from the xkb text itself — the
// text the core sends apps, so the two never disagree.
//
// A reader of the compiled form `xkbcli compile-keymap` prints (and every
// compositor sends), not an xkb compiler: no includes, group 1 only, the
// first four levels, with what the standard types do with them (level 2
// Shift, 3 LevelThree, 4 both). Keysyms are read from the names the
// built-in layouts use (keysyms-data.ts), Uxxxx and one-character names;
// a character spelled with any other name has no key here (the app still
// types it from the keymap itself).

import { KEYSYM_CHARS } from './keysyms-data.js';

/** KeyboardEvent.code → linux evdev keycode: the keys a page can send. */
export const EVDEV                                               = {
  Escape: 1, Digit1: 2, Digit2: 3, Digit3: 4, Digit4: 5, Digit5: 6, Digit6: 7, Digit7: 8,
  Digit8: 9, Digit9: 10, Digit0: 11, Minus: 12, Equal: 13, Backspace: 14, Tab: 15,
  KeyQ: 16, KeyW: 17, KeyE: 18, KeyR: 19, KeyT: 20, KeyY: 21, KeyU: 22, KeyI: 23, KeyO: 24,
  KeyP: 25, BracketLeft: 26, BracketRight: 27, Enter: 28, ControlLeft: 29, KeyA: 30,
  KeyS: 31, KeyD: 32, KeyF: 33, KeyG: 34, KeyH: 35, KeyJ: 36, KeyK: 37, KeyL: 38,
  Semicolon: 39, Quote: 40, Backquote: 41, ShiftLeft: 42, Backslash: 43, KeyZ: 44,
  KeyX: 45, KeyC: 46, KeyV: 47, KeyB: 48, KeyN: 49, KeyM: 50, Comma: 51, Period: 52,
  Slash: 53, ShiftRight: 54, NumpadMultiply: 55, AltLeft: 56, Space: 57, CapsLock: 58,
  F1: 59, F2: 60, F3: 61, F4: 62, F5: 63, F6: 64, F7: 65, F8: 66, F9: 67, F10: 68,
  F11: 87, F12: 88, ControlRight: 97, AltRight: 100, Home: 102, ArrowUp: 103,
  PageUp: 104, ArrowLeft: 105, ArrowRight: 106, End: 107, ArrowDown: 108,
  PageDown: 109, Insert: 110, Delete: 111, MetaLeft: 125, MetaRight: 126,
  // the keypad and the rest of a full keyboard (all in the core's keymap)
  NumLock: 69, ScrollLock: 70, Numpad7: 71, Numpad8: 72, Numpad9: 73, NumpadSubtract: 74,
  Numpad4: 75, Numpad5: 76, Numpad6: 77, NumpadAdd: 78, Numpad1: 79, Numpad2: 80,
  Numpad3: 81, Numpad0: 82, NumpadDecimal: 83, IntlBackslash: 86, NumpadEnter: 96,
  NumpadDivide: 98, PrintScreen: 99, NumpadEqual: 117, Pause: 119, ContextMenu: 127,
  IntlRo: 89, IntlYen: 124, // (Brazilian ABNT2's extra key; Japanese)
};
const SENDABLE = new Set(Object.values(EVDEV));

/** A character on a keymap: the evdev `code` of its key and the `level`
 *  (0 plain, 1 Shift, 2 level 3 — AltGr —, 3 AltGr+Shift). `caps`: Caps
 *  Lock swaps levels 0 and 1 on that key (letters). */
                           
               
                
                
 

/** A keymap as the engine reads it (parseKeymap). */
                             
                                           
                        
                                                                           
                                                                                
                                        
                                                                        
                                                                           
                                                     
                                                      
                                                             
                                         
                                                                       
                                            
                          
                                                                        
                     
                             
 

// keysym name → character
let keysymChars                             = null;
function keysymChar(name        )         {
  if (name.length === 1) return name;
  const u = /^U([0-9a-fA-F]{4,6})$/.exec(name);
  if (u) {
    const cp = parseInt(u[1], 16);
    return cp >= 0x20 && cp !== 0x7f && cp <= 0x10ffff ? String.fromCodePoint(cp) : '';
  }
  if (!keysymChars) {
    keysymChars = new Map();
    for (const pair of KEYSYM_CHARS.split(' ')) {
      const i = pair.indexOf(':');
      keysymChars.set(pair.slice(0, i), String.fromCodePoint(parseInt(pair.slice(i + 1), 16)));
    }
  }
  return keysymChars.get(name) ?? '';
}

// the body of `kw [name] { … };` (brace-matched), or null
function section(text        , kw        )                {
  const at = text.search(new RegExp(`\\b${kw}\\b`));
  if (at < 0) return null;
  const open = text.indexOf('{', at);
  if (open < 0) return null;
  let depth = 0;
  for (let i = open; i < text.length; i++) {
    if (text[i] === '{') depth++;
    else if (text[i] === '}' && --depth === 0) return text.slice(open + 1, i);
  }
  return null;
}

const REAL_MODS                         = {
  shift: 1, lock: 2, control: 4, mod1: 8, mod2: 16, mod3: 32, mod4: 64, mod5: 128,
};
// what a modifier keysym does, and the real modifier that is when the
// keymap's modifier_map doesn't say (the standard mapping)
                                                                                  
const MOD_CLASS                           = {
  Shift_L: 'shift', Shift_R: 'shift', Caps_Lock: 'caps', Control_L: 'ctrl', Control_R: 'ctrl',
  Alt_L: 'alt', Alt_R: 'alt', Meta_L: 'alt', Meta_R: 'alt', Num_Lock: 'num',
  ISO_Level5_Shift: 'l5', Super_L: 'super', Super_R: 'super', Hyper_L: 'super', Hyper_R: 'super',
  ISO_Level3_Shift: 'l3',
};
const CLASS_MASK                           = { shift: 1, caps: 2, ctrl: 4, alt: 8, num: 16, l5: 32, super: 64, l3: 128 };
const MAX_KEY_MODS = 64; // core/src/compositor.zig max_key_mods

/** Read an xkb keymap (the compiled form `xkbcli compile-keymap` prints).
 *  Throws if it has no xkb_keycodes or xkb_symbols section. */
export function parseKeymap(text        )             {
  if (typeof text !== 'string') throw new TypeError('keymap: not a string');
  const src = text.replace(/\/\/[^\n]*/g, '');
  const keycodes = section(src, 'xkb_keycodes');
  const symbols = section(src, 'xkb_symbols');
  if (keycodes === null || symbols === null) throw new Error('keymap: no xkb_keycodes or xkb_symbols section');

  // key name → evdev code (xkb keycode − 8)
  const codes = new Map                ();
  for (const m of keycodes.matchAll(/<([^>]+)>\s*=\s*(\d+)\s*;/g)) codes.set(m[1], Number(m[2]) - 8);
  for (const m of keycodes.matchAll(/\balias\s*<([^>]+)>\s*=\s*<([^>]+)>\s*;/g)) {
    const c = codes.get(m[2]);
    if (c !== undefined && !codes.has(m[1])) codes.set(m[1], c);
  }

  // the keys: name, group 1's keysyms, the explicit type
                                                                                   
  const keys        = [];
  const keyRe = /\bkey\s*<([^>]+)>\s*\{/g;
  for (let m; (m = keyRe.exec(symbols));) {
    let depth = 1, i = keyRe.lastIndex;
    for (; i < symbols.length && depth > 0; i++) {
      if (symbols[i] === '{') depth++;
      else if (symbols[i] === '}') depth--;
    }
    const body = symbols.slice(keyRe.lastIndex, i - 1);
    keyRe.lastIndex = i;
    const code = codes.get(m[1]);
    if (code === undefined || code < 0) continue;
    const type = /\btype\s*(?:\[\s*(?:1|Group1)\s*\])?\s*=\s*"([^"]*)"/i.exec(body)?.[1] ?? null;
    let list = /\bsymbols\s*\[\s*(?:1|Group1)\s*\]\s*=\s*\[([^\]]*)\]/i.exec(body)?.[1];
    if (list === undefined && !/\bsymbols\s*\[/i.test(body)) {
      // the short form: the first bare list (not another field's)
      list = /\[([^\]]*)\]/.exec(body.replace(/\b\w+\s*\[[^\]]*\]\s*=\s*\[[^\]]*\]/g, ''))?.[1];
    }
    const syms = list === undefined ? [] : list.split(',').map((s) => s.trim());
    keys.push({ name: m[1], code, syms, type });
  }

  // modifier_map: real modifier → the keys (by name or keysym) it lists
  const modmap = new Map                (); // key name or keysym → real mods
  for (const m of symbols.matchAll(/\bmodifier_map\s+(\w+)\s*\{([^}]*)\}/g)) {
    const bit = REAL_MODS[m[1].toLowerCase()];
    if (!bit) continue;
    for (const item of m[2].split(',')) {
      const k = item.trim();
      const name = /^<([^>]+)>$/.exec(k)?.[1];
      const key = name ?? k;
      if (key) modmap.set(key, (modmap.get(key) ?? 0) | bit);
    }
  }
  const modmapOf = (k     ) => (modmap.get(k.name) ?? 0) | (modmap.get(k.syms[0]) ?? 0);
  // each modifier class's real modifier: the modmap of a key doing it
  // (us.xkb: Alt is Mod1, LevelThree Mod5), else the standard one
  const classMask = { ...CLASS_MASK };
  const seen = new Set          ();
  for (const k of keys) {
    const cls = MOD_CLASS[k.syms[0]];
    const mm = cls && modmapOf(k);
    if (cls && mm && !seen.has(cls)) { classMask[cls] = mm; seen.add(cls); }
  }

  const mods           = [];
  const levels = new Map                    ();
  const byCode = new Map                  ();
  let level3 = 0;
  for (const k of keys) {
    const cls = MOD_CLASS[k.syms[0]];
    if (cls) {
      const mask = (modmapOf(k) || classMask[cls]) & 0xff;
      const lock = cls === 'caps' || cls === 'num';
      if (mask && k.code <= 0xffff && mods.length < MAX_KEY_MODS) mods.push(k.code | mask << 16 | (lock ? 1 << 24 : 0));
      if (cls === 'l3' && (level3 === 0 || k.code === 100)) level3 = k.code;
      continue;
    }
    // only keys a page sends (EVDEV): not XF86 ones (EuroSign is AltGr+E),
    // not the keypad
    if (!SENDABLE.has(k.code) || /^KP/.test(k.name) || (k.type && /KEYPAD/.test(k.type))) continue;
    const chars = k.syms.slice(0, 4).map(keysymChar);
    byCode.set(k.code, chars);
    // a caps key: its type says so, or (no type: xkb picks one) its first
    // two levels are a letter's cases
    const caps = k.type ? /ALPHABETIC/.test(k.type) : !!chars[0] && chars[0] !== chars[1] && chars[0].toUpperCase() === chars[1];
    chars.forEach((ch, level) => {
      if (!ch || [...ch].length !== 1) return;
      let list = levels.get(ch);
      if (!list) levels.set(ch, list = []);
      list.push({ code: k.code, level, caps });
    });
  }
  for (const list of levels.values()) list.sort((a, b) => a.level - b.level || a.code - b.code);

  const none                      = [];
  return {
    text,
    keys: (ch) => levels.get(ch) ?? none,
    key(ch, capsLock) {
      const k = levels.get(ch)?.[0];
      if (!k) return null;
      return capsLock && k.caps && k.level < 2 ? { ...k, level: k.level ^ 1 } : k;
    },
    chars: (code) => byCode.get(code) ?? [],
    level3,
    mods: Uint32Array.from(mods),
  };
}
