/* run: 0 — narrow casts and signed widen must truncate / sign-extend. */
#include <stdint.h>

char narrow_char(int x) {
	return (char)x;
}

short narrow_short(int x) {
	return (short)x;
}

bool to_bool(int x) {
	return (bool)x;
}

uint64_t widen_u64(int x) {
	return x;
}

int main() {
	if ((int)narrow_char(0x1234) != 0x34) {
		return 1;
	}
	if ((int)narrow_short(0x123456) != 0x3456) {
		return 2;
	}
	if ((int)to_bool(2) != 1) {
		return 3;
	}
	if ((int)to_bool(0) != 0) {
		return 4;
	}
	if (widen_u64(-1) != (uint64_t)-1) {
		return 5;
	}
	{
		char c = 255;
		if ((int)(c += 1) != 0) {
			return 6;
		}
		if ((int)c != 0) {
			return 7;
		}
	}
	return 0;
}
