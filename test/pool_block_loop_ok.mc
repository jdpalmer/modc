// ok:
// A pool block freed at the end of one loop trip is a fresh pool on the next.

#include <stdio.h>

int main() {
	for (int i = 0; i < 2; i++) {
		pool once {
			char[..] out = { 0 };
			if (once.copy(&out, "trip")) {
				printf("%d %d\n", i, (int)len(out));
			}
		}
	}
	return 0;
}
