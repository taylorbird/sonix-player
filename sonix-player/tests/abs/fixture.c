#include "test.h"

#include <stdlib.h>
#include <unistd.h>

char *read_fixture(const char *name) {
	char path[512];
	const char *dir = getenv("ABS_FIXTURES");
	snprintf(path, sizeof(path), "%s/%s", dir && dir[0] ? dir : "fixtures", name);
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "missing fixture %s\n", path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *buf = malloc((size_t)n + 1);
	if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
		free(buf);
		buf = NULL;
	}
	if (buf)
		buf[n] = '\0';
	fclose(f);
	return buf;
}

const char *test_tmpdir(void) {
	static char dir[256];
	const char *base = getenv("TMPDIR");
	snprintf(dir, sizeof(dir), "%s/abs-test-XXXXXX", base && base[0] ? base : "/tmp");
	return mkdtemp(dir);
}
