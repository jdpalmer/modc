// fail: F:owned value 'p' never released or retained
// fail: F:use of released value 'q'
#include <stdlib.h>

[[provides]] char* create() {
	return malloc(4);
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
