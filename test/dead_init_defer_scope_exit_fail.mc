// fail: F:initializer of 'x' is never used
// A defer body runs at scope exit, after x is reassigned, so it never
// reads x's initializer.

#include <stdio.h>

int main() {
	int x = 0;
	defer printf("%d\n", x);
	x = 5;
	return 0;
}
