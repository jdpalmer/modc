// fail: F:use of released value 'p'
#include <stdlib.h>

void take([[releases]] char* p) {
	free(p);
}

void indirect() {
	void(*fn)([[releases]] char*) = &take;
	char* p = malloc(4);
	fn(p);
	*p = 'x';
}
