/* run: 0 — const-eval casts, float→int, and unsigned compare/wrap. */
#include <stdint.h>

enum { CharTrunc = (char)256 };
enum { FloatTrunc = (int)3.9 };
enum { UMaxGt = ((uint64_t)-1 > 1) };
enum { UAddWrap = 0xffffffffu + 1u };

int f(int x) {
	switch (x) {
	case (char)256:
		return 1;
	case 511:
		return 2;
	default:
		return 0;
	}
}

int main() {
	if (CharTrunc != 0) {
		return 1;
	}
	if (FloatTrunc != 3) {
		return 2;
	}
	if (UMaxGt != 1) {
		return 3;
	}
	if (UAddWrap != 0) {
		return 4;
	}
	if (f(0) != 1) {
		return 5;
	}
	if (f(511) != 2) {
		return 6;
	}
	return 0;
}
