/* Output that discards everything (for example, when listing dependencies) */
#include <stddef.h>

#include "blam.h"

static int
blam_null_write(struct blam *b, const void *data, size_t len) {
	return len;
}

static int
blam_null_write_string(struct blam *b, const char *str) {
	return 0;
}

static int
blam_null_nop(struct blam *b) {
	return 0;
}

static struct blam blam_null = {
	.write = blam_null_write,
	.write_string = blam_null_write_string,
	.flush = blam_null_nop,
	.close = blam_null_nop,
};

struct blam *
blam_null_init(void *ctx) {
	return &blam_null;
}
