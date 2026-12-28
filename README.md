# Fluffy Linux

it's not ready yet

Fluffy is a [Linux From Scratch](https://www.linuxfromscratch.org/) distro
with (heavy) Fluffy customizations.  The books (LFS and BLFS 13.1-systemd) say
what is built: the packages, their versions, options and patches.  Fluffy
changes how it is laid out and installed: each package is a read-only image of
its own under `/sw`, and programs find each other through wildcards
(`/sw/*/bin`).

It also takes liberties of its own:

- nitro starts the system and its services, not systemd.
- It runs in a browser tab too, on Unkernel: [try.libfluffy.so](https://try.libfluffy.so).
  Its programs are compiled to WebAssembly for that: [how that works](WASM.md).
- There is no documentation, only `--help`.

LFS is done; BLFS is under way, a desktop first.

| Pipeline | Status |
|---|---|
| Packages | [![Build status](https://badge.buildkite.com/ecf03d84bc955375d96d639148f973c571271791dbafb4d90c.svg)](https://buildkite.com/fluffy-linux/fluffy) |
| Mirrors | [![Build status](https://badge.buildkite.com/8c9804a64988d3e7089aeafad48f5c2c5bee33e4861fb075cc.svg)](https://buildkite.com/fluffy-linux/mirror) |
| GC | [![Build status](https://badge.buildkite.com/363aa12e70b51ce812418fc5f87ec9134c9e5e1cd30c9558b0.svg)](https://buildkite.com/fluffy-linux/gc) |

## License and sources

What is here, Fluffy's own programs, recipes and CI, is under the MIT License
(`LICENSE`); `CREDITS.md` has the notices of the books that the recipes follow.

Every package keeps the license of the project it comes from, and its image
has the text.  Its source is public: the recipe in `sw/` names it, a repository
of [github.com/fluffy-linux](https://github.com/fluffy-linux) and a commit
there, with our changes as commits on top of the project's own release.

## Prior art

TODO: write up how each compares with Fluffy. Known so far:

- **Linux From Scratch** and **Beyond Linux From Scratch**: Fluffy's baseline
  (13.1-systemd) for versions, build steps and patches.
- **distri** (Michael Stapelberg): one read-only SquashFS image per package
  (Fluffy's are erofs), mounted at run time, the closest to Fluffy's
  package model.  It finds
  dependencies by exact versioned paths and FUSE exchange directories, where
  Fluffy searches `/sw/*/...` globs.
- **GoboLinux**: each package in its own tree, `/Programs/<Name>/<Version>`.
- **Nix** and **Guix**: sources pinned by commit and content hash, and a
  content-addressed binary cache.
- **Yocto / OpenEmbedded**: recipes that take a git URL plus an exact
  revision (`SRCREV`), like Fluffy's ARCHIVES git entries.
- **Fedora / CentOS source-git** (Packit): a package as upstream's git with
  the distribution's changes as commits on it.
- **Debian**: `git-buildpackage` patch queues and **dgit**.
- **git-ubuntu**: every published Ubuntu source package version imported
  into git, like Fluffy's replays of release tarballs.
