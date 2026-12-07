// fail: F:initializer of 'x' is never used
// Locals declared inside loop bodies get the same dead-initializer check.

#include <stdio.h>

int main(int argc) {
	while (argc > 5) {
		int x = 0;
		x = argc;
		printf("%d\n", x);
		argc--;
	}
	return 0;
}
