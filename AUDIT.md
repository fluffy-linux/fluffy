# Staying on top of security fixes: the plan

**Status: a plan, 2026-12-29.  Nothing here is built.**  Fluffy is for
experimentation, and its login says so.  This is what it needs before anybody
should rely on it.  The numbers were measured that day on Fluffy's own
packages, unless a line says "guess".

## What we want

1. For every package, we know which CVEs affect it.  If we can't know, we say
   so: "nobody looked" must never read as "nothing found".
2. For every CVE, we know whether a fix exists that we can take.
3. We know which fixes we have taken.
4. `swctl audit` tells a user which open CVEs their system has, with links.
5. All of it runs by itself.  People decide; they don't search.

Two rules limit the design:

- **No web API.**  Everything a user needs is a static, signed file.
- **Nobody tells us what they have installed.**  The comparison happens on
  their machine.

## The release model it serves

Fluffy works as Debian does: within a release a package keeps its version, and
fixes are backported into it.  It does not follow the latest versions.

There will be a release branch of this repository, with a development branch
beside it.  A release's worlds and their packages are never deleted while the
release is maintained.  (`swctl add` installs from the world a system is on, so
that world's packages must still exist.  The audit itself doesn't need them.)

This has one large consequence: **the version number says nothing about
security.**  A curl that stays at 8.21.0 is "vulnerable" for ever to any scanner
that compares versions, and to any question about the upstream commit.  Only
our own commits know what is fixed.

It also makes some things easier.  Versions don't move, so bugs that upstream
adds later never reach us.

How long upstream supports a version matters more for a release than how new it
is, above all for the kernel and OpenSSL.  The work grows with each release
maintained, so: one at a time, with a short overlap.

## Part 1: knowing what affects us

### No single source is enough

438 possible findings, not triaged, in 58 of our 246 source repositories.  None
was in CISA's list of exploited vulnerabilities.

| Source | How it is asked | Finds | Misses, for example |
|---|---|---|---|
| OSV | by upstream commit | 303 | all 47 of sqlite's |
| Debian's tracker | by package name | 294 | 42 of OpenSSL's 45 |
| Alpine's secdb | by package name | 166 | glibc, libssh2, binutils |
| Wolfi's secdb | by package name | 29 | most of the above |

What that taught:

- **An empty answer is not a clean one.**  OSV has nothing for sqlite, whose
  git is a conversion from Fossil.  Debian probably has no OpenSSL 4.0, so a
  comparison with its 3.x versions calls ours fixed.
- **Names can't be guessed.**  gcc, glib, gtk, libpng and Python are called
  something else elsewhere.
- **106 repositories are in none of the four.**  Many are icons, fonts and
  headers.  kmod, libdrm and readline are not.
- **The upstream commit can be found by itself**, from the tag under the
  `fluffy/` branch: for 256 of 262 pins.  The rest (what Ghostty vendors, Rust's
  backtrace, Unkernel) are written down by hand.
- **NVD can't be the base.**  Since April 2026 it analyzes only an estimated
  15 to 20 % of new CVEs in full.

### So: every recipe says who it is

A recipe names its source in the databases: at least its name in Debian and in
Alpine, or "none", with a reason.  CI fails for a recipe that says nothing.  The
format is open.

Sources that need their own way:

- **The kernel:** its own CVE repository (git.kernel.org's `vulns`).  Not
  measured yet.
- **Vendored crates:** each `Cargo.lock`, to OSV, by crate and version.
- **Bundled C libraries** (CMake's curl, Python's expat, libgit2 in Rust
  crates): OSV can recognize a library by its files' hashes, as an experiment.
  On two tries it got one right and one version wrong.  A person writes the
  version down.  Better is not to bundle: build against our own package.
- **The BLFS and LFS advisories:** they are about our packages at our versions.
  On 2026-12-24 there were 190 for 13.1, 59 of them for 31 of our packages.

### Every finding gets one of these answers

The words are OpenVEX's, so that other tools can read ours later.

- **affected**: with whether upstream has a fix.
- **not affected**: always with a written reason, such as "the vulnerable code
  isn't in this version" or "we don't build that part".
- **fixed**: a commit of ours says so (Part 2).
- **under investigation**: nobody has decided yet.  This is where everything
  starts, and it is shown to users as open.

The reasons for "not affected" live in one file in this repository.

## Part 2: fixing

### Where a fix comes from, in this order

1. **Upstream has a stable branch for our version** (glibc, Python): merge it.
   It costs least, and carries fixes that no database lists: glibc's
   `release/2.44/master` had 113 commits, three CVEs among them that OSV didn't
   have.  *Open: this moves Python from 3.14.7 to 3.14.8 within a release.
   Recommended, not decided.*
2. **No such branch** (curl): backport each fix.
3. **The fix is too invasive:** upgrade that one package, as a stated exception,
   or leave it as "not fixed yet in Fluffy".  A risky backport can be worse than
   the bug.

### Git is the record

The commit on our fork that fixes a CVE has a line for it, as Yocto's patches
have, and names the upstream commit it comes from:

    CVE: CVE-2026-12345
    (cherry picked from commit 0123456789...)

Nothing else keeps track of what is fixed.  The daily check compares the
upstream commit named with the fix that OSV names, where it names one.

### What git can do alone

Tried on four of the hardest packages.  "Git alone" means that the code applied,
not that it was built or tested, nor that it
fixed anything: see "Merged clean, did not fix it".

| | Findings | Git alone | Real conflict | Already ours | No usable fix commit |
|---|---|---|---|---|---|
| curl | 50 | 30 | 20 | 0 | 0 |
| libxml2 | 20 | 9 | 0 | 1 | 10 |
| expat | 19 | 4 | 2 | 0 | 13 |
| libssh2 | 15 | 5 | 4 | 3 | 3 |
| all | 104 | 48 | 26 | 4 | 26 |

13 of curl's 30 had conflicts only in tests or documentation.

Of the 78 fixes whose commit is known, **52 bring no test**.

### What a model is for

We are few, and Debian's maintainers are many.  A mid-priced Claude model, run
through the Claude Agent SDK, does the two things that ordinary code can't:

1. **Merging:** conflicts, and fixes that merged clean but did not fix the
   vulnerability (below).
2. **Tests that prove a fix**, where upstream has none.

Everything else is ordinary code around it: finding the CVE and its fix, the
cherry-pick, the builds, running the tests, the commit with its `CVE:` line,
signing and pushing.  **The model returns a patch, and never decides that
something is fixed.**

### Merged clean, did not fix it

This is the dangerous case, because nothing complains: git applies the fix, the
package builds, its old tests pass, and the hole is still there.  It happens
when

- the fix relies on an earlier change that we don't have;
- our older code has the same bug in a second place, which upstream had already
  removed or rewritten;
- the code that the fix changes isn't the code that runs in our version.

So a clean merge is a candidate, not a fix.  Only the proof below makes it one.
When the proof fails, the merge is treated like a conflict: the model gets the
fix, our source and the failing test, and the CVE stays "not fixed yet in
Fluffy" until the proof passes.  The `CVE:` line is written only then.

### The proof of a fix

A test that a model wrote must itself be proved, and upstream lets us do that
without our backport:

| The test on | must |
|---|---|
| upstream, just before the fix | fail |
| upstream, with the fix | pass |
| our version, without the backport | fail |
| our version, with the backport | pass |

- All four are run by ordinary code, for every fix, the clean merges too, and
  with upstream's test where there is one.
- One run writes the test and another the backport.  The second can't change
  the test.
- Many of these bugs are reads out of bounds, which often do no visible harm.
  Their tests run in a build with AddressSanitizer.
- If our version still fails with the backport, the fix merged but did not fix
  it: see above.
- If our version passes without the backport, we may not be affected, or the
  test may not reach the bug in our older code.  A person looks.  It is never
  marked "not affected" by itself.
- Some fixes can't reasonably be tested: races, timing leaks, other platforms,
  "hardening".  For these, the model's comparison with upstream's fix is all
  there is against a clean merge that fixes nothing.  They are marked "fixed, not proven by a test", with the reason,
  and need approval.

### Safeguards

- Advisories and upstream's commits are text from strangers.  The model runs in
  a sandbox without secrets, network or push rights.
- Each run has a spending limit.
- When it gives up, declines or fails the tests, the CVE stays "not fixed yet in
  Fluffy".  A test for a vulnerability is close to an exploit, so the model's
  own safeguards may decline some.  How often is unknown.
- What a model wrote waits on a branch until somebody approves it.  A backport
  can pass every test and still miss the hole.

### What it costs (guess)

$0.30 to $1 for each job.  For these four packages that is 26 conflicts and 52
tests, so $25 to $80 once, plus the comparison of the clean merges with
upstream's fixes.  Afterwards only new CVEs cost anything.  A trial replaces
these guesses.

### How fast

Fixing glibc or OpenSSL rebuilds the world.  Ordinary fixes go together, weekly.
What is being exploited, or can be from outside, goes at once.

## Part 3: `swctl audit`

### One file for each release

Each line is a package and a CVE, with the range of worlds that have it:

    package  CVE            affected from  fixed in    link
    curl     CVE-2026-1111  2026-11-02     2026-12-30  https://...
    sqlite   CVE-2026-2222  2026-11-02     not yet     https://...
    grub     CVE-2026-3333  2026-11-02     no fix      https://...

(The CVEs are made up.)

`swctl audit` fetches this one file, checks its signature and compares it with
the world installed.  That works because a system is always on exactly one world,
whose manifest is on its disk, and a manifest carries its commit's date, by
which `swctl upgrade` already refuses to go back.

It prints each open CVE with its link and one of three marks:

- `(fixed on upgrade)`: a newer world has the fix.
- `(not fixed yet in Fluffy)`: a fix exists, and we haven't taken it.
- `(no fix available)`: upstream has none either.

It also prints:

- **the packages that no source covers**, as "not covered";
- **the file's age**, with a warning when it is old.  Otherwise a daily job that
  has stopped, or a server that hands out an old file, looks like good news.

### Why ranges

| | Size | Fetches | Its weakness |
|---|---|---|---|
| A file for each manifest | CVEs × manifests | 1 | mostly repeats itself |
| A log of changes | the changes | one for each change | slowest for the most outdated systems; one missing piece breaks it |
| **Ranges** | CVEs | 1 | the ranges must be worked out correctly |

- 438 findings are roughly 50 KB (guess).
- The file is made anew every day, whole, from this repository's history: which
  source commit each world pinned, and which `CVE:` lines that commit has below
  it.  When we learn that a CVE goes back further, the next file is right, and
  nothing has to be corrected.
- "Affected from" is nearly always the release's first world, as versions don't
  move.
- Everybody fetches the same file, from the registry that has the worlds.  It
  tells the server no more than `swctl upgrade` does.
- It is separate from the world, because CVEs appear after a world is built.

## The order to build it in

Each step is useful without the next.  None needs a release branch: `main` can be
audited as if it were one.

1. Recipes name themselves in the databases; CI fails for one that doesn't.
2. The daily job: the sources asked, the file written, only what is new reported.
3. `swctl audit`.
4. The backports that git can do alone, with their builds and tests.
5. A trial of the model on three fixes: a conflict in curl, a fix of libssh2's
   that has no test, and a clean merge that has no test.  It answers what a job
   costs, how often the model declines, and whether the proof above holds.
6. The model in the daily job.

## Not decided

- May a package follow upstream's stable branch within a release?
- Who approves what a model wrote, and does a clean, proven cherry-pick need
  approval at all?
- How a recipe writes its names, and where the "not affected" reasons live.
- How long a release is maintained.
- Do we publish our answers as OSV or OpenVEX, so that other scanners stop
  reporting what we have fixed?

## How others do it

- [Debian](https://security-team.debian.org/security_tracker.html): one list of
  every CVE, triaged by people; "not affected" with a reason.
- [Yocto](https://docs.yoctoproject.org/security-manual/vulnerabilities.html):
  `CVE_PRODUCT` names a recipe in the databases, a `CVE:` line in a patch marks
  it fixed, `CVE_STATUS` gives the reason for ignoring one.
- [Alpine](https://gitlab.alpinelinux.org/alpine/security/secdb): the recipe
  lists which version fixed which CVEs; a published file is made from that.
- [Chainguard and Wolfi](https://www.chainguard.dev/docs/chainguard/containers/security-and-compliance/vulnerability-management/scanner-flags-fixed-cve):
  dated events for each package and CVE, published as OSV.
- [NixOS](https://github.com/nixos/nix-security-tracker): matches are only
  suggestions, which people accept or reject.
- [JFrog Xray](https://docs.jfrog.com/security/docs/contextual-analysis-of-cves):
  whether a CVE can be exploited in this artifact, not just whether it is there.
- [OSV](https://osv.dev/blog/posts/introducing-broad-c-c++-support): ranges of
  git commits, for C and C++ too.
- [OpenVEX](https://github.com/openvex/spec): the words for the answers.
- [On NVD's change](https://labs.cloudsecurityalliance.org/research/csa-research-note-nist-nvd-enrichment-overhaul-20260429-csa/),
  April 2026.
