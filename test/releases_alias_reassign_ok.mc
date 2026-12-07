// ok:
// Rebinding a freed pointer must leave its old alias group, not poison the new source.

#include <stdlib.h>
#include <stdio.h>

int main() {
	char* p = malloc(16);
	char* r = p;
	*r = 'a';
	free(p);
	char* q = malloc(16);
	p = q;
	*q = 'x';
	printf("%c\n", *p);
	r = NULL;
	free(q);
	return 0;
}
