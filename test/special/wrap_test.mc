/* --release: signed overflow wraps (two's complement). Run via Makefile. */
#include <assert.h>

int wrap_add_max() {
	int x = 2147483647;
	return x + 1;
}

int wrap_mul() {
	int x = 1073741824;
	/* 2^30 */
	return x * 2;
}

int main() {
	int a = wrap_add_max();
	int m = wrap_mul();
	assert_eq(a, (int)0x80000000);
	assert_eq(m, (int)0x80000000);
	return 0;
}
