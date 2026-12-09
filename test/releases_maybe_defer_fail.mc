// fail: F:use of released value 'p'

#include <stdlib.h>

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void use_after([[releases?]] char* p) {
	{
		defer maybe_dispose(p);
	}
	*p = 'x';
}
