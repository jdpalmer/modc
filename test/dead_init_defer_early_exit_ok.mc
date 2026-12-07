// ok:
// return, break and continue run pending defers, which read the
// initializer on those paths before the later reassignment.

#include <stdio.h>

int pick(int argc) {
	int x = 1;
	defer printf("%d\n", x);
	if (argc > 1) {
		return 1;
	}
	x = 2;
	return 0;
}

int main(int argc, char** argv) {
	(void)argv;
	for (int i = 0; i < argc; i++) {
		int y = i;
		defer printf("%d\n", y);
		if (i == 0) {
			continue;
		}
		if (i > 3) {
			break;
		}
		y = 7;
	}
	return pick(argc);
}
