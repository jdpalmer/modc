// ok:
// A store in one case does not hide a read of the initializer in a later case.

#include <stdio.h>

int main(int argc) {
	int x = 7;
	switch (argc) {
	case 1:
		x = 1;
		printf("%d\n", x);
		break;
	case 2:
		printf("%d\n", x);
		break;
	default:
		break;
	}
	return 0;
}
