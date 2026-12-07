// ok:
// Releasing one element must not mark the whole array released.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* a = malloc(4);
	char* b = malloc(4);
	char* names[2] = { a, b };
	free(names[0]);
	printf("%p\n", (void*)names[1]);
	free(names[1]);
	return 0;
}
