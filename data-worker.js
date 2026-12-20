// Fluffy in the browser: the data disk's jobs that need a worker of their
// own, data-worker.js beside its index.html (sw/unkernel-page.html,
// dataJob()): moving the data disk the page kept in IndexedDB before
// (2026-12-16) to OPFS, which only a dedicated worker writes (its
// synchronous files), and clearing the moved IndexedDB copy's blocks
// afterwards, a transaction per batch, off the page's thread.  One job
// per worker, {op, name, version}: it posts its progress and log lines,
// then "done" (with the job's result) or "error", and the page ends it.
// The SDK is the pinned one, the sdk/ beside the worker's own URL (sw.js;
// light/data-worker.js's, light/sdk/, which imports this file).  (Upstream's web
// demo, web/src/data-worker.ts, MIT, Pooya Parsa.)
addEventListener("message", async ({ data: job }) => {
	try {
		const { clearMovedDataDisk, migrateDataDisk } = await import(new URL("sdk/js/web.js", self.location.href).href);
		const log = (msg) => postMessage({ t: "log", msg });
		const disk = { name: job.name, version: job.version, log };
		if (job.op !== "migrate" && job.op !== "clear-moved") throw new Error(`no job ${job.op}`);
		const value = job.op === "migrate" ? await migrateDataDisk({ ...disk, onProgress: ({ done, total }) => postMessage({ t: "progress", done, total }) })
			: await clearMovedDataDisk(disk);
		postMessage({ t: "done", value });
	} catch (e) {
		postMessage({ t: "error", name: e?.name ?? "Error", message: e?.message ?? String(e) });
	}
});
