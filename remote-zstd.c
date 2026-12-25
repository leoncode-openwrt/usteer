/* SPDX-License-Identifier: GPL-2.0-only */
#include <dlfcn.h>
#include <errno.h>
#include <string.h>

#include "usteer.h"
#include "remote-message.h"
#include "remote-zstd.h"

/* Keep the daemon usable on images without libzstd. Resolve the stable
 * one-shot API once, on first use in the single-threaded event loop.
 */
static struct {
	size_t (*compress)(void *, size_t, const void *, size_t, int);
	size_t (*decompress)(void *, size_t, const void *, size_t);
	unsigned long long (*content_size)(const void *, size_t);
	size_t (*frame_size)(const void *, size_t);
} zstd;

bool usteer_zstd_available(void)
{
	static bool tried, ready;
	void *lib;

	if (tried)
		return ready;

	tried = true;
	lib = dlopen("libzstd.so.1", RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		return false;

	zstd.compress = dlsym(lib, "ZSTD_compress");
	zstd.decompress = dlsym(lib, "ZSTD_decompress");
	zstd.content_size = dlsym(lib, "ZSTD_getFrameContentSize");
	zstd.frame_size = dlsym(lib, "ZSTD_findFrameCompressedSize");
	ready = zstd.compress && zstd.decompress && zstd.content_size && zstd.frame_size;
	if (!ready)
		dlclose(lib);
	return ready;
}

size_t usteer_zstd_encode(const void *src, size_t len, void *dst, size_t limit)
{
	size_t size;

	if (!limit || limit > USTEER_REMOTE_MAX_PAYLOAD ||
	    len > APMGR_BUFLEN || !usteer_zstd_available())
		return 0;

	size = zstd.compress(dst, limit, src, len, 1);
	/* zstd errors are size_t values outside the destination capacity. */
	return size <= limit && size < len ? size : 0;
}

int usteer_zstd_decode(void **data, size_t len)
{
	static const unsigned char magic[] = { 0x28, 0xb5, 0x2f, 0xfd };
	static uint32_t decoded[APMGR_BUFLEN / sizeof(uint32_t)];
	unsigned long long size;

	if (len < sizeof(magic) || memcmp(*data, magic, sizeof(magic)))
		return len;

	if (len > USTEER_REMOTE_MAX_PAYLOAD || !usteer_zstd_available())
		return -EBADMSG;

	/* Exactly one self-contained frame with a known, bounded output size. */
	size = zstd.content_size(*data, len);
	if (size < sizeof(struct blob_attr) || size > sizeof(decoded) ||
	    zstd.frame_size(*data, len) != len ||
	    zstd.decompress(decoded, sizeof(decoded), *data, len) != size)
		return -EBADMSG;

	*data = decoded;
	return size;
}
