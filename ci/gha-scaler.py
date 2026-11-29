#!/usr/bin/env python3
"""ci/gha-scaler.py: start GitHub-hosted runners for the gha, gha-promote and
mirror queues' jobs.

Run by .github/workflows/buildkite-agent.yml's scaler job, one per branch
(its concurrency group), on a push and every 15 minutes.  Every 30 s it reads
each queue (gha; gha-promote, for promote steps; mirror, for the mirror
sync) from Buildkite's agent metrics and starts agent runs of the same
workflow (workflow_dispatch, its input queue naming the queue) while jobs
wait beyond the idle agents and the agent runs whose agent hasn't connected
yet (a run takes about 2 minutes to set its runner up), keeping at most MAX
agent runs in flight for gha, one for gha-promote and MIRROR_MAX for mirror
(its sync is mostly network-bound, and each agent takes jobs back to back).
A run is the queue's by its name, "agent <queue>" (the workflow's run-name;
older runs, named otherwise, are gha's).  Being the only one deciding, the
cap is exact.  It exits after QUIET seconds with no job waiting or running
and no agent run in flight.

A run still queued after STALE seconds is not counted: a hosted runner
takes a run within a minute or so, and GitHub can leave a run queued for
good, with no jobs (one made while the repository's Actions were off), and
won't cancel it.  Counted, it would stand for a runner that never comes.

Environment: BUILDKITE_AGENT_TOKEN (any agent token of the cluster, for the
metrics), GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_REF_NAME;
MAX (4), MIRROR_MAX (4), QUIET (300) and STALE (600) optional.  The tokens
are never printed.  DRY_RUN=1: one round, saying what it would start and
starting nothing (GITHUB_TOKEN then needs only to read the runs).
"""
import calendar, json, os, time, urllib.request

BK, GH = os.environ["BUILDKITE_AGENT_TOKEN"], os.environ["GITHUB_TOKEN"]
REPO, REF = os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_REF_NAME"]
MAX, QUIET = int(os.environ.get("MAX", "4")), int(os.environ.get("QUIET", "300"))
STALE = int(os.environ.get("STALE", "600"))
MIRROR_MAX, DRY = int(os.environ.get("MIRROR_MAX", "4")), os.environ.get("DRY_RUN") == "1"
API = f"https://api.github.com/repos/{REPO}/actions/workflows/buildkite-agent.yml"


def call(url, auth, method="GET", body=None):
    req = urllib.request.Request(url, method=method,
        headers={"Authorization": auth, "Accept": "application/vnd.github+json"},
        data=None if body is None else json.dumps(body).encode())
    with urllib.request.urlopen(req, timeout=30) as resp:
        text = resp.read()
        return json.loads(text) if text else {}


QUEUES = {"gha": MAX, "gha-promote": 1, "mirror": MIRROR_MAX}


def queue_of(run):
    title = run.get("display_title") or ""
    return title[len("agent "):] if title.startswith("agent ") and title[len("agent "):] in QUEUES else "gha"


quiet_since = time.time()
while True:
    try:
        m = call("https://agent.buildkite.com/v3/metrics", "Token " + BK)
        all_runs = [r for s in ("queued", "in_progress")
                    for r in call(f"{API}/runs?status={s}&event=workflow_dispatch&per_page=50",
                                  "Bearer " + GH).get("workflow_runs", [])
                    if s == "in_progress" or time.time() - calendar.timegm(
                        time.strptime(r["created_at"], "%Y-%m-%dT%H:%M:%SZ")) < STALE]
        busy = False
        for queue, most in QUEUES.items():
            jobs = m.get("jobs", {}).get("queues", {}).get(queue, {})
            agents = m.get("agents", {}).get("queues", {}).get(queue, {})
            waiting, running = int(jobs.get("scheduled", 0)), int(jobs.get("running", 0))
            idle, connected = int(agents.get("idle", 0)), int(agents.get("total", 0))
            runs = [r for r in all_runs if queue_of(r) == queue]
            pending = max(0, len(runs) - connected)
            want = max(0, min(waiting - idle - pending, most - len(runs)))
            for _ in range(0 if DRY else want):
                call(f"{API}/dispatches", "Bearer " + GH, "POST", {"ref": REF, "inputs": {"queue": queue}})
            print(time.strftime("%H:%M:%S"), f"{queue}: waiting={waiting} running={running} idle={idle} "
                  f"agent runs={len(runs)} (no agent yet {pending}): "
                  f"{'would start' if DRY else 'started'} {want}", flush=True)
            busy = busy or waiting or running or runs
        if DRY:
            break
        if busy:
            quiet_since = time.time()
        elif time.time() - quiet_since >= QUIET:
            print("quiet: done", flush=True)
            break
    except Exception as e:
        print(time.strftime("%H:%M:%S"), "error:", type(e).__name__, flush=True)
        if DRY:
            raise SystemExit(1)
    time.sleep(30)
