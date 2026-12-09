// fail: F:cannot release a value scheduled for release by defer

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void owner([[releases?]] char* p) {
	defer maybe_dispose(p);
	free(p);
}
