// fail: F:use of released value 'p'
// The for step runs after the body, so it sees the body's release.

#include <stdlib.h>
#include <stdio.h>

void show(char* p) {
	printf("%p\n", (void*)p);
}

int main() {
	char* p = malloc(4);
	for (int i = 0; i < 1; show(p)) {
		free(p);
		i++;
	}
	return 0;
}
