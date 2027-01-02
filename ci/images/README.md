---
pretty_name: Fluffy Linux's disks for the browser
license: other
license_name: each-program-its-own
license_link: https://github.com/fluffy-linux/fluffy#license-and-sources
viewer: false
---

# Fluffy Linux's disks for the browser

What [try.libfluffy.so](https://try.libfluffy.so) (`unkernel/`) and
[light.libfluffy.so](https://light.libfluffy.so) (`unkernel-light/`) start: a
directory for each build, named by its time and the first seven digits of its
commit of [fluffy-linux/fluffy](https://github.com/fluffy-linux/fluffy), and
kept for a year.

## Licenses and source

- `seed.btrfs`, the disk, holds many programs, each under the license of the
  project it comes from, many of them the GNU General Public License.  In the
  running system, look in the program's directory, `/sw/NAME`.
- `vmlinux32.wasm.gz` and `vmlinux32-smp.wasm.gz` (without `.gz` in directories of
  before 2027) are Linux, with Unkernel's and our changes, under the GNU General Public License, version 2 (`LICENSE.GPL-2.0`).
- `sdk/` is Unkernel's SDK, under the MIT License (`LICENSE.MIT`).

The complete source of a directory's files is public.  In
[fluffy-linux/fluffy](https://github.com/fluffy-linux/fluffy), at the
directory's commit, `sw/` has the recipe of every program: it names the source,
a repository of [github.com/fluffy-linux](https://github.com/fluffy-linux) and
a commit there with our changes on top of the project's own release, and how it
is built.
