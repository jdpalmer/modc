/* run: 0 — unsuffixed hex must not wrap into a 32-bit int type. */
#include <stdint.h>

int main() {
	if ((int)sizeof(0xffffffffffffffff) != 8) {
		return 1;
	}
	if ((int)sizeof(0xffffffff80000000) != 8) {
		return 2;
	}
	if ((int)sizeof(0x7fffffff) != 4) {
		return 3;
	}
	if ((uint64_t)0xffffffffffffffff != (uint64_t)-1) {
		return 4;
	}
	return 0;
}
