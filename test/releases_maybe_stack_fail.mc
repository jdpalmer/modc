// fail: F:cannot pass a stack address to [[releases?]]

#include <stdlib.h>

void maybe_dispose([[releases?]] int* p) {
	free(p);
}

void caller() {
	int value = 1;
	maybe_dispose(&value);
}
