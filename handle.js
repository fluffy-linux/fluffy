// A window's buttons on a phone (frames.js), as Samsung's floating windows
// have them (the user, 2026-12-23: "Maybe we could take after Samsung's
// window management"): a tap on the handle at a window's top shows them, and
// a tap elsewhere, or on one, puts them away.

const SVG = (d) => `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${d}"/></svg>`;
export const ICONS = { min: SVG("M6 18h12"), max: SVG("M6 6h12v12h-12z"), close: SVG("M6 6l12 12M18 6l-12 12"), keyboard: SVG("M3 6h18v12h-18zM7 10h.01M11 10h.01M15 10h.01M8 14h8"), console: SVG("M5 7l5 5-5 5M12 17h7") };

// handle(layer, actions): the buttons, in layer.  actions: min, max, close
// and type (its keyboard), each of a window.
export function handle(layer, { min, max, close, type }) {
	const tools = document.createElement("div");
	tools.className = "tools";
	tools.popover = "auto";
	let w = null;
	const button = (title, icon, act) => {
		const b = document.createElement("button");
		b.type = "button";
		b.tabIndex = -1;
		b.title = title;
		b.innerHTML = icon;
		b.addEventListener("click", () => { tools.hidePopover(); act(w); });
		return b;
	};
	const maximize = button("Maximize", ICONS.max, max);
	tools.append(
		button("Keyboard", ICONS.keyboard, type),
		button("Minimize", ICONS.min, min), maximize, button("Close", ICONS.close, close));
	// (The browser's focus stays where wland put it.)
	tools.addEventListener("mousedown", (e) => e.preventDefault());
	layer.append(tools);
	return {
		open: () => tools.matches(":popover-open"),
		// For window, above its title where there is room; fixed: of one size.
		show(window, title, fixed) {
			w = window;
			maximize.hidden = fixed;
			maximize.title = w.maximized ? "Restore" : "Maximize";
			tools.showPopover();
			const r = title.getBoundingClientRect(), left = r.left + (r.width - tools.offsetWidth) / 2;
			tools.style.left = `${Math.max(4, Math.min(left, innerWidth - tools.offsetWidth - 4))}px`;
			tools.style.top = `${Math.max(4, r.top - tools.offsetHeight - 4)}px`;
		},
	};
}
