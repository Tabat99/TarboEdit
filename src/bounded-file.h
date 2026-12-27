/* GTK-independent bounded file reads shared by documents and configuration. */
#ifndef TARBOEDIT_BOUNDED_FILE_H
#define TARBOEDIT_BOUNDED_FILE_H

#include <gio/gio.h>

/* Read a regular file, enforcing the byte limit on the actual stream.
 * The caller owns the returned NUL-terminated bytes and optional ETag.
 * The length excludes the terminator, and the contents may be binary. */
char *bounded_file_read(GFile *file, gsize limit, gsize *length, char **etag,
                        GCancellable *cancel, GError **error);

/* Hash a regular file under the same byte and revision checks, in fixed-size chunks. */
char *bounded_file_sha256(GFile *file, gsize limit, char **etag,
                          GCancellable *cancel, GError **error);

#endif
