#!/usr/bin/env python3
"""ci/gha-scaler.py: start GitHub-hosted runners for the gha, gha-arm64,
gha-promote, gha-arm64-promote and mirror queues' jobs.

Run by .github/workflows/buildkite-agent.yml's scaler job, one per branch
(its concurrency group), on a push and every 15 minutes.  Every 30 s it reads
each queue (gha and gha-arm64, x86_64's and aarch64's builds; gha-promote
and gha-arm64-promote, their promote steps; mirror, for the mirror sync)
from Buildkite's agent metrics and starts agent runs of the same workflow
(workflow_dispatch, its input queue naming the queue, which picks the
runner: ubuntu-24.04-arm for the -arm64 queues) while jobs wait beyond the
idle agents and the agent runs whose agent hasn't connected yet (a run
takes about 2 minutes to set its runner up), keeping at most MAX agent
runs in flight for each build queue, one for each promote queue and
MIRROR_MAX for mirror (its sync is mostly network-bound, and each agent
takes jobs back to back), and never more than TOTAL agents, connected or
on their way, in all: GitHub's Free plan runs 20 jobs at once, across the
organization's public repositories, and this scaler is one of them (the
user, 2026-12-11: "scale to 19 + 1", once Buildkite Pro lifted its own
cap of 10 connected agents).  The room left is handed out a runner at a
time to the queues with jobs waiting, in turn, so that both
architectures' builds share it when both have work, and either may take
it all when the other has none.
A run is the queue's by its name, "agent <queue>" (the workflow's
run-name).  Being the only one deciding, the
cap is exact.  It exits after QUIET seconds with no job waiting or running
and no agent run in flight.

A run still queued after STALE seconds is not counted: a hosted runner
takes a run within a minute or so, and GitHub can leave a run queued for
good, with no jobs (one made while the repository's Actions were off), and
won't cancel it.  Counted, it would stand for a runner that never comes.

Environment: BUILDKITE_AGENT_TOKEN (any agent token of the cluster, for the
metrics), GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_REF_NAME;
MAX (19), MIRROR_MAX (4), TOTAL (19), QUIET (300) and STALE (600) optional.  The tokens
are never printed.  DRY_RUN=1: one round, saying what it would start and
starting nothing (GITHUB_TOKEN then needs only to read the runs).

HTTP is curl's, as everywhere in CI (ci/fluffyci/registry.py), its
Authorization header in its config on stdin, never on a command line or
in the environment: a request is tried once (the next round, 30 s later,
asks again; a dispatch tried twice could start two runners), and any
failure is the round's error.  (This file is fetched alone, without the
rest of ci/: its own curl call.)
"""
import calendar, json, os, subprocess, time

BK, GH = os.environ["BUILDKITE_AGENT_TOKEN"], os.environ["GITHUB_TOKEN"]
REPO, REF = os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_REF_NAME"]
MAX, QUIET = int(os.environ.get("MAX", "19")), int(os.environ.get("QUIET", "300"))
STALE = int(os.environ.get("STALE", "600"))
MIRROR_MAX, DRY = int(os.environ.get("MIRROR_MAX", "4")), os.environ.get("DRY_RUN") == "1"
TOTAL = int(os.environ.get("TOTAL", "19"))  # agents at once, all queues: GitHub Free's 20 jobs, less the scaler's
API = f"https://api.github.com/repos/{REPO}/actions/workflows/buildkite-agent.yml"


def call(url, auth, method="GET", body=None):
    """The JSON of url's answer, {} for none; RuntimeError on curl's
    failure or an HTTP error (--fail)."""
    config = f'header = "Authorization: {auth}"\nheader = "Accept: application/vnd.github+json"\n'
    args = ["curl", "--config", "-", "--silent", "--show-error", "--fail", "--max-time", "30",
            "--request", method, "--url", url]
    if body is not None:
        args += ["--header", "Content-Type: application/json", "--data-binary", json.dumps(body)]
    r = subprocess.run(args, input=config.encode(), stdout=subprocess.PIPE)
    if r.returncode:
        raise RuntimeError(f"curl {method} {url.split('?')[0]}: {r.returncode}")
    return json.loads(r.stdout) if r.stdout.strip() else {}


QUEUES = {"gha": MAX, "gha-arm64": MAX, "gha-promote": 1, "gha-arm64-promote": 1, "mirror": MIRROR_MAX}


def queue_of(run):
    return (run.get("display_title") or "").removeprefix("agent ")


quiet_since = time.time()
while True:
    try:
        m = call("https://agent.buildkite.com/v3/metrics", "Token " + BK)
        all_runs = [r for s in ("queued", "in_progress")
                    for r in call(f"{API}/runs?status={s}&event=workflow_dispatch&per_page=50",
                                  "Bearer " + GH).get("workflow_runs", [])
                    if s == "in_progress" or time.time() - calendar.timegm(
                        time.strptime(r["created_at"], "%Y-%m-%dT%H:%M:%SZ")) < STALE]
        busy, want, said = False, {}, {}
        # The room: TOTAL less every agent connected, of any queue, and
        # every run of ours whose agent isn't connected yet.
        room = TOTAL - sum(int(a.get("total", 0)) for a in m.get("agents", {}).get("queues", {}).values())
        for queue, most in QUEUES.items():
            jobs = m.get("jobs", {}).get("queues", {}).get(queue, {})
            agents = m.get("agents", {}).get("queues", {}).get(queue, {})
            waiting, running = int(jobs.get("scheduled", 0)), int(jobs.get("running", 0))
            idle, connected = int(agents.get("idle", 0)), int(agents.get("total", 0))
            runs = [r for r in all_runs if queue_of(r) == queue]
            pending = max(0, len(runs) - connected)
            room -= pending
            want[queue] = max(0, min(waiting - idle - pending, most - len(runs)))
            said[queue] = (f"{queue}: waiting={waiting} running={running} idle={idle} "
                           f"agent runs={len(runs)} (no agent yet {pending})")
            busy = busy or waiting or running or runs
        # The room handed out a runner at a time, the queues in turn.
        start = dict.fromkeys(QUEUES, 0)
        while room > 0 and any(want[q] > start[q] for q in QUEUES):
            for q in QUEUES:
                if room > 0 and want[q] > start[q]:
                    start[q] += 1
                    room -= 1
        for queue in QUEUES:
            for _ in range(0 if DRY else start[queue]):
                call(f"{API}/dispatches", "Bearer " + GH, "POST", {"ref": REF, "inputs": {"queue": queue}})
            print(time.strftime("%H:%M:%S"), f"{said[queue]}: wanted {want[queue]}, "
                  f"{'would start' if DRY else 'started'} {start[queue]}", flush=True)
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
