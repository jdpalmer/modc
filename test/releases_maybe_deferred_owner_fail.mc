// fail: F:cannot pass an owned value to [[releases?]]
// fail: F:cannot release a value scheduled for release by defer

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void owner() {
	char* p = malloc(4);
	defer free(p);
	maybe_dispose(p);
}
