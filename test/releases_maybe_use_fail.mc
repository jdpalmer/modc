// fail: F:use of released value 'p'

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p, bool dispose) {
	if (dispose) {
		free(p);
	}
}

void use_after([[releases?]] char* p) {
	maybe_dispose(p, false);
	*p = 'x';
}
