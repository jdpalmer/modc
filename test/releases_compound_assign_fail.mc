// fail: F:use of released value 'p'
// Compound assignment reads the old value, unlike plain reassignment.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* p = malloc(16);
	free(p);
	p += 1;
	printf("%p\n", (void*)p);
	return 0;
}
