/*
 * libfluffy: the rules Fluffy's tools share, once: swctl (C, linked) and
 * swbuild, bootstrap.sh and the tests (bash, through ctypes.sh, by
 * common.sh).  What a package's image is called, the NEEDS walk, a
 * system's /etc/sw/fstab, a root's grub.cfg and /swmount, mounting a
 * tree by swmount, sha256s kept in xattrs, and the registry client.
 * Every fstab is read and written by libmount.
 *
 * A function that can fail returns -1 (or NULL) and leaves its message
 * in fl_error(), as the caller would print it, so that the caller fails
 * its own way: swctl exits; swbuild's bash runs its EXIT traps.  A
 * function that hands back a string or list allocates it (malloc); the
 * caller frees it (fl_free from bash).  Functions meant for ctypes.sh
 * take and give text, one item a line, where C callers take arrays.
 */
#ifndef LIBFLUFFY_H
#define LIBFLUFFY_H

#include <libmount/libmount.h>

#include "libfluffy-core.h"

/* ---- fstabs through libmount ---- */

/* A new table (comments kept, a line libmount can't parse a failure),
 * or FILE's lines in one. */
struct libmnt_table *fl_table_new(void);
struct libmnt_table *fl_table_load(const char *file);
/* T written as FILE at once (libmount's rename), its directory made. */
int fl_table_save(struct libmnt_table *t, const char *file);
/* A line's field, "" for none. */
const char *fl_str(const char *v);
/* The line FS's option KEY, unquoted, malloc'd; NULL without it (or on
 * a failure: fl_error set, *failed 1). */
char *fl_fs_opt(struct libmnt_fs *fs, const char *key, int *failed);
/* The line FS's NEEDS (X-fluffy.needs) into L, as bash's IFS=, read -a
 * splits them; FINAL: each -passN NEED read as its final. */
int fl_fs_needs(struct libmnt_fs *fs, int final, struct fl_strv *l);
/* For bash: FS's NEEDS one a line. */
char *fl_fs_needs_text(struct libmnt_fs *fs, int final);
/* Whether FS is a group's line (its target a name, not a path). */
int fl_fs_is_group(struct libmnt_fs *fs);
/* FS's option KEY set to VALUE by libmount's own setter. */
int fl_fs_set_opt(struct libmnt_fs *fs, const char *key, const char *value);
/* The source of the line of T (or the fstab FILE) mounted at TARGET,
 * malloc'd: "" without one; NULL on a failure. */
char *fl_table_source(struct libmnt_table *t, const char *target);
char *fl_fstab_source(const char *file, const char *target);
/* table_names: by package (its image's, of any version), each line of
 * T into M (struct libmnt_fs *), a group's line none; a second line of
 * one package fails. */
int fl_table_names(struct libmnt_table *t, struct fl_map *m);
/* For bash: "PKG LINE" lines, LINE the line's address. */
char *fl_table_names_text(struct libmnt_table *t);

/* ---- groups and the world's header ---- */

/* A group: its name and its members (its line's NEEDS). */
struct fl_group {
    char *name;
    struct fl_strv members;
    int gone;
};
struct fl_groups {
    struct fl_group *v;
    size_t n;
};
/* groups_of: T's groups, in order of their lines; a keep mark, a group
 * not plainly named or two lines of one fail. */
int fl_groups_of(struct libmnt_table *t, struct fl_groups *g);
struct fl_group *fl_group_get(struct fl_groups *g, const char *name);
struct fl_group *fl_group_add(struct fl_groups *g, const char *name);
/* For bash: "NAME MEMBER MEMBER..." lines. */
char *fl_groups_text(struct libmnt_table *t);
/* The world manifests' format this libfluffy reads and swctl installs,
 * their first line's N ("# fluffy-world N"); ci/fluffyci/world.py's
 * FORMAT_N writes it.  3 since 2026-12-17: erofs images (2: SquashFS);
 * a world of another format is refused, never read (NOTES, principle 0). */
#define FL_WORLD_FORMAT 3
/* fl_world_format: the world manifest T's format, its first line's N;
 * -1 if it has no such line.  fl_world_format_current: FL_WORLD_FORMAT,
 * for bash (swbuild's native-1). */
int fl_world_format(struct libmnt_table *t);
int fl_world_format_current(void);
/* world_header: the world manifest T's header ("KEY VALUE" lines),
 * malloc'd; NULL unless it is one of this format. */
char *fl_world_header(struct libmnt_table *t);
/* world_header_file: the same of the world manifest FILE, from its first
 * lines alone (its "#" lines), not a parse of all of it. */
char *fl_world_header_file(const char *file);
/* KEY's value in a header (fl_world_header's), malloc'd, or NULL. */
char *fl_header_get(const char *header, const char *key);

/* ---- the NEEDS walk (needs_closure) ---- */

/* LINE_OF: NAME's line, or NULL. */
typedef struct libmnt_fs *(*fl_line_of)(const char *name, void *ctx);
/* needs_closure: ROOTs and all they NEED, transitively, into OUT, each
 * after what it NEEDS (depth first).  Without FINAL, NEEDS as named, a
 * cycle a failure; with FINAL, as a system mounts them: a -passN NEED
 * read as its final, the cycles that makes passed over.  A name without
 * a line fails, naming what NEEDS it. */
int fl_needs_closure(fl_line_of line_of, void *ctx, int final, char *const *roots, size_t n,
                     struct fl_strv *out);
/* For bash: the walk by T's lines by package (table_names), ROOTS one a
 * line; the closure one a line, "NAME LINE". */
char *fl_closure_text(struct libmnt_table *t, int final, const char *roots);

/* ---- a system's /etc/sw/fstab (system_fstab) ---- */

/* FILE written as a system's selection: swctl's header, each group's
 * line by name, then each of the N named lines (NAMES[i], LINES[i]) by
 * name, as a system mounts it (its comment left out, its NEEDS finals,
 * its image in /var/sw). */
int fl_system_fstab(const char *file, struct fl_groups *g, char *const *names,
                    struct libmnt_fs *const *lines, size_t n);
/* For bash: GROUPS as fl_groups_text gives them, LINES "NAME LINE". */
int fl_system_fstab_text(const char *file, const char *groups, const char *lines);

/* ---- sha256s, kept in an xattr ---- */

#define FL_SHA256_XATTR "user.fluffy.sha256"
/* FILE hashed into HEX (65 bytes), by OpenSSL's libcrypto (the user,
 * 2026-12-16: "Then let's just use libcrypto"); -1 if it can't be read. */
int fl_sha256_file(const char *file, char *hex);
/* sha256_keep: SUM into FILE's xattr. */
void fl_sha256_keep(const char *file, const char *sum);
/* sha256_hash: FILE hashed, and kept. */
int fl_sha256_hash(const char *file, char *hex);
/* sha256_of: FILE's sha256 from its xattr, else hashed and kept. */
int fl_sha256_of(const char *file, char *hex);
/* check_sha256: 1 if FILE is a file whose sha256 is SUM, else 0. */
int fl_check_sha256(const char *file, const char *sum);

/* signify_verify: whether SIG (signify's format: a comment line, then
 * base64 of "Ed", an 8-byte keynum and the 64-byte Ed25519 signature) is
 * a good signature of MSG's bytes by PUB (a comment line, then base64 of
 * "Ed", the keynum and the 32-byte public key), as signify -V checks it:
 * the keynums equal, pure Ed25519, by libcrypto (the user, 2026-12-16:
 * "We can use libcrypto to replace signify too").  Each file only in the
 * form signify writes it, nothing else (the user, 2026-12-17): its comment
 * line, 1 to 1023 bytes after "untrusted comment: ", its base64 as one
 * line, each line ended by a newline, nothing after; signify itself takes
 * more (signify-test.sh).  1 good, 0 not (why in fl_error()). */
int fl_signify_verify(const char *pub, const char *msg, const char *sig);

/* ---- processes ---- */

/* fl_run: ARGV (PATH searched) run by posix_spawn, INPUT on its stdin
 * (NULL: /dev/null), its stdout (and stderr, with BOTH) into *OUT if OUT
 * is given; its wait status, or -1. */
int fl_run(char *const argv[], const char *input, char **out, int both);

/* ---- mounting ---- */

/* SRC (a package's erofs image, or a deferred build's tree) mounted on
 * TGT read-only, nodev, nosuid, straight from its file (erofs's
 * file-backed mounts: no loop device), with FL_IMAGE_MOUNT_OPTIONS. */
int fl_mount_image(const char *src, const char *tgt);
/* swmount_lines: T's lines mounted by the swmount binary SWMOUNT in this
 * process's mount namespace (which the caller has made its own): T made
 * /etc/sw/fstab there by an overlay on /etc whose upper layer is a tmpfs
 * on /run, both taken away once swmount has mounted the tree. */
int fl_swmount_lines(const char *swmount, struct libmnt_table *t);
/* install_swmount: ROOT's /swmount replaced by IMAGE's bin/swmount in
 * one rename, when they differ (IMAGE mounted in a child's own mount
 * namespace). */
int fl_install_swmount(const char *root, const char *image);

/* ---- grub.cfg and snapshots ---- */

#define FL_SNAPSHOTS "/.snapshots"
#define FL_SNAPSHOTS_KEPT 5
/* ROOT's swctl snapshots (ROOT/.snapshots/ *.swctl-*), oldest first. */
void fl_snapshots_of(const char *root, struct fl_strv *out);
/* write_grub: ROOT's /boot/grub/grub.cfg written anew for its
 * /etc/sw/fstab and its snapshots; left as it is, said, when ROOT can't
 * boot by it. */
int fl_write_grub(const char *root);

/* ---- the registry (OCI, read) ---- */

/* registry_use: HOST/REPOSITORY, read anonymously or as TOKEN_FILE's
 * user ("" for none). */
int fl_registry_use(const char *name, const char *token_file);
/* reg_get: each of the N FILES whose sha256 isn't SUMS[i] fetched by it
 * (all at once, the meter's total SIZES, their lines' X-fluffy.size),
 * checked (its sha256, then its size), synced, given its xattr, renamed
 * into place. */
int fl_reg_get(char *const *files, char *const *sums, const long long *sizes, size_t n);
/* For bash: "FILE SUM SIZE" lines. */
int fl_reg_get_text(const char *lines);
/* A byte count, S's decimal digits, into SIZE; -1 if S is none. */
int fl_size_of(const char *s, long long *size);
/* The line FS's image's size (X-fluffy.size) into SIZE; -1 without one,
 * or not a byte count (said). */
int fl_fs_size(struct libmnt_fs *fs, long long *size);
/* reg_manifest: TAG's manifest (an index: this platform's world's, the
 * kernel deciding) into *OUT; 0, 1 not there, 2 failed (said). */
int fl_reg_manifest(const char *tag, char **out);
/* reg_layer: the sha256 of MANIFEST's layer of MEDIATYPE into SUM (65
 * bytes) and its size into SIZE; -1 without one, or without its size. */
int fl_reg_layer(const char *manifest, const char *mediatype, char *sum, long long *size);
/* reg_image_digests: for bash, TAGS (one a line) looked up at once, their
 * manifests written into the empty directory DIR and removed; "TAG SUM
 * SIZE" lines for those there (a missing one left out), SIZE the layer's
 * as the manifest gives it. */
char *fl_reg_image_digests(const char *dir, const char *tags);
/* http_get: URL fetched into FILE by curl, with the registry's HTTP
 * policy (retries, timeouts), its first try given up after a minute below
 * 1 MB/s, --fail; curl's exit status. */
int fl_http_get(const char *url, const char *file, const char *protocols);

#endif
