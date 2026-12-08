// fail: F:owned value 'p' never released or retained
// Discarding an unreachable backedge must not hide a leak on the return path.

#include <stdlib.h>

void leak() {
	do {
		char* p = malloc(4);
		*p = 'x';
		return;
	} while (0);
}
