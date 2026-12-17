/*
 * libfluffy-core.h: the part of libfluffy (libfluffy.h) that needs neither
 * libmount nor libcrypto: libfluffy-core.c, an object of its own in
 * libfluffy.a, which swmount, static, links alone.  A function that can
 * fail returns -1 (or NULL) and leaves its message in fl_error().
 */
#ifndef LIBFLUFFY_CORE_H
#define LIBFLUFFY_CORE_H

#include <stddef.h>

/* The last failure's message. */
const char *fl_error(void);
/* fl_fail: FMT made the failure's message; -1. */
int fl_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* fl_log: FMT, a line on stderr (bash's log). */
void fl_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* fl_free: P freed (for bash, which gets malloc'd strings back). */
void fl_free(void *p);

/* ---- lists and maps (glibc's tsearch), for both tools ---- */

struct fl_strv {
    char **v;
    size_t n, cap;
};
void fl_strv_add(struct fl_strv *l, const char *s);
int fl_strv_has(const struct fl_strv *l, const char *s);
void fl_strv_sort(struct fl_strv *l);          /* LC_ALL=C sort's order */
char *fl_strv_join(const struct fl_strv *l, const char *sep);
void fl_strv_free(struct fl_strv *l);
/* fl_strv_split: TEXT's lines (or SEP-separated fields) into L. */
void fl_strv_split(struct fl_strv *l, const char *text, int sep);

/* A map by name (bash's associative arrays), on tsearch: its names in
 * sorted order by fl_map_keys.  A value of NULL is no entry. */
struct fl_map {
    void *root;
    size_t n;
};
void *fl_map_get(const struct fl_map *m, const char *key);
void fl_map_put(struct fl_map *m, const char *key, void *val);
void fl_map_keys(const struct fl_map *m, struct fl_strv *keys);

/* ---- names ---- */

/* Whether S is one path component: [a-zA-Z0-9][a-zA-Z0-9._+-]* . */
int fl_plain_name(const char *s);
/* Where S ends in -passN, the '-'; else NULL. */
const char *fl_pass_suffix(const char *s);
/* PKG less any -passN, malloc'd. */
char *fl_mount_name(const char *pkg);
/* IMAGE's package, version and sha256, from PKG-VERSION.SHA256.erofs
 * in any directory (each malloc'd, each pointer may be NULL); 0, or -1
 * if it is not so named (no message). */
int fl_image_parts(const char *image, char **pkg, char **ver, char **sum);
/* image_path: /var/sw/PKG-VERSION.SHA256.erofs, malloc'd. */
char *fl_image_path(const char *pkg, const char *ver, const char *sum);
/* For bash: "PKG VERSION SHA256", or NULL. */
char *fl_image_parts_text(const char *image);
/* The last part of PATH (its file name). */
const char *fl_base_name(const char *path);
/* human: BYTES as a person reads them into BUF: whole KiB under a MiB,
 * MiB or GiB to a tenth above (the download meter's, swctl's sizes). */
void fl_human(char *buf, size_t len, double bytes);

/* ---- a group's line, a package's mount ---- */

/* Whether a line mounted at TARGET is a group's: a name, not a path (a
 * group mounts nothing; its members are its NEEDS). */
int fl_is_group_target(const char *target);
/* The options every mount of an image takes (swmount's, libfluffy's
 * fl_mount_image): its blocks read from the image's file with direct I/O,
 * so that what a package's files hold is cached once, in their own page
 * cache, and not again as the image file's (measured 2026-12-17, the
 * browser guest at 512 MiB: about 70 MB of page cache less after reading
 * gcc's files, the reads as fast; NOTES, "Packages are erofs images").
 * Where the file can't be read so, erofs reads it through the cache. */
#define FL_IMAGE_MOUNT_OPTIONS "directio"

/* fl_mount_sources: the mounts MOUNTINFO lists (/proc/PID/mountinfo),
 * each one's source, what was mounted (a package's: its image's path, as
 * it was given to mount), into SOURCES by its mount ID, in decimal; -1 if
 * MOUNTINFO can't be read. */
int fl_mount_sources(const char *mountinfo, struct fl_map *sources);
/* The image mounted on DIR: the source, in SOURCES (fl_mount_sources of a
 * process that sees DIR's mount), of the mount whose root DIR is,
 * malloc'd; NULL if DIR is no mount's root, or none SOURCES has. */
char *fl_mounted_image(const struct fl_map *sources, const char *dir);
/* Whether the images A and B are one: each is named by its sha256, so
 * equal file names are equal images, wherever each file is. */
int fl_same_image(const char *a, const char *b);

#endif
