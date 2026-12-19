// Minimal host test harness for the Audiobookshelf modules. Built by
// `make abs-test` with the plain host compiler: no SDL, no ALSA, no LVGL.
#ifndef ABS_TEST_H
#define ABS_TEST_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int t_fail __attribute__((unused)), t_run __attribute__((unused));

static inline void t_check(int ok, const char *file, int line, const char *what) {
	t_run++;
	if (!ok) {
		t_fail++;
		fprintf(stderr, "%s:%d: CHECK(%s)\n", file, line, what);
	}
}

// One-line macros: the project's clang-format (ColumnLimit 1000) pads the
// continuation backslashes of a multi-line macro out to column 1000.
#define CHECK(c) t_check(!!(c), __FILE__, __LINE__, #c)
#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)
#define CHECK_NEAR(a, b) CHECK(fabs((double)(a) - (double)(b)) < 0.001)

static inline int t_report(const char *file) {
	printf("%s: %d checks, %d failed\n", file, t_run, t_fail);
	return t_fail != 0;
}

// Reads $ABS_FIXTURES/<name> (default: fixtures/<name>). malloc'd, NUL
// terminated; NULL if missing.
char *read_fixture(const char *name);

// A fresh empty directory under the system temp dir, for file round-trips.
const char *test_tmpdir(void);

#endif
