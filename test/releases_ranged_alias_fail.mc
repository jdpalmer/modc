// fail: F:use of released value
// A ranged() view shares storage with its source pointer.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* raw = malloc(8);
	char[..] v = ranged(raw, 8);
	free(raw);
	printf("%c\n", v[0]);
	return 0;
}
