// ok:
// A release followed by break leaves the loop; it does not reach the next iteration.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* p = malloc(4);
	if (p == NULL) {
		return 1;
	}
	int i = 0;
	for (;;) {
		*p = 'a';
		if (i == 5) {
			free(p);
			break;
		}
		i++;
	}
	printf("%d\n", i);
	return 0;
}
