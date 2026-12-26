// The phone's keyboard (windows.js), opened, or closed, for an app that
// doesn't ask for it: keyboard(sink) gives what does it.  sink is wland's
// element with the browser's focus: it sets its inputMode to "text", which
// opens the keyboard, only while the app takes text by Wayland's text input.
// What is typed reaches any app, as keys, and as it was typed: a keyboard
// that corrects a word takes back what the app has got already, which
// nobody hears of, and says the word once more ("helloHello": the user,
// 2026-12-26, "could you make it so the first letter isn't capital when I
// type, and autocorrect don't automatically apply").
export function keyboard(sink) {
	for (const [name, value] of Object.entries({ autocapitalize: "none", autocomplete: "off", autocorrect: "off", spellcheck: "false" }))
		sink.setAttribute(name, value);
	// What wland has set, which it still reads; and whether we want one.
	let theirs = sink.inputMode, ours = false;
	const set = () => sink.setAttribute("inputmode", ours ? "text" : theirs);
	Object.defineProperty(sink, "inputMode", { get: () => theirs, set(mode) { theirs = mode; set(); } });
	// (Until the focus is gone, not only moved out and in to be read again.)
	sink.addEventListener("blur", () => queueMicrotask(() => {
		if (document.activeElement === sink) return;
		ours = false;
		set();
	}));
	return () => {
		ours = !ours;
		set();
		sink.blur();
		sink.focus({ preventScroll: true });
	};
}
