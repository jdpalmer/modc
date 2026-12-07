// fail: F:use of released value
// Storing into an element does not rebind the slice; it still views raw.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* raw = malloc(8);
	if (raw == NULL) {
		return 1;
	}
	char[..] v = ranged(raw, 8);
	v[0] = 'x';
	free(raw);
	printf("%c\n", v[1]);
	return 0;
}
