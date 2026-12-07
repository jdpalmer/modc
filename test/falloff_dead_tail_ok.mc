// ok:
// Statements after a return are unreachable and must not count as falling off.

#include <stdio.h>

int sw(int x) {
	switch (x) {
	case 1:
		return 1;
		break;
	case 2:
		return 2;
		printf("dead\n");
	default:
		return 0;
	}
}

int blk(int x) {
	if (x) {
		return 1;
	}
	return 0;
	printf("dead\n");
}

int main() {
	return sw(1) + blk(0) - 1;
}
