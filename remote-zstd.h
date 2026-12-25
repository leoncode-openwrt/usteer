/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef USTEER_REMOTE_ZSTD_H
#define USTEER_REMOTE_ZSTD_H

#include <stdbool.h>
#include <stddef.h>

bool usteer_zstd_available(void);
/* Return zero to use the ordinary MTU-bounded sender. */
size_t usteer_zstd_encode(const void *src, size_t len, void *dst, size_t limit);
/* Pass plain input through. Decoded storage lasts until the next call. */
int usteer_zstd_decode(void **data, size_t len);

#endif
