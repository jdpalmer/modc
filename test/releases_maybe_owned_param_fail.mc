// fail: F:cannot pass an owned value to [[releases?]]

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void owner([[releases]] char* p) {
	maybe_dispose(p);
}
