// fail: F:cannot pass an owned value to [[releases?]]

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void owner() {
	char* p = malloc(4);
	defer maybe_dispose(p);
}
