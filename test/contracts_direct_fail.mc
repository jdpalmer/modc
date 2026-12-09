// fail: F:owned value 'p' never released or retained
// fail: F:use of released value 'q'
// fail: F:cannot pass an owned value to [[releases?]]
#include <stdlib.h>

[[provides]] char* create() {
	return malloc(4);
}

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

void leak() {
	char* p = create();
	(void)*p;
}

void use_after() {
	char* q = create();
	free(q);
	*q = 'x';
}

void mismatch() {
	auto p = create();
	maybe_dispose(p);
}
