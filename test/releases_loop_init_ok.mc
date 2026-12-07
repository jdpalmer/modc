// ok:
// A for-init rebinding a released pointer runs before the condition and step.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* p = malloc(4);
	free(p);
	for (p = malloc(4); p != NULL; p = NULL) {
		*p = 'x';
		printf("%c\n", *p);
		free(p);
	}
	return 0;
}
