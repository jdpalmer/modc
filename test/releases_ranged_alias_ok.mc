// ok:
// Releasing the source of a ranged() view discharges the view's ownership.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* raw = malloc(8);
	if (raw == NULL) {
		return 1;
	}
	char[..] v = ranged(raw, 8);
	v[0] = 'x';
	printf("%c\n", v[0]);
	free(raw);
	return 0;
}
