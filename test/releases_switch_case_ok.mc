// ok:
// A release in one case does not reach a sibling case entered by the switch jump.

#include <stdlib.h>
#include <stdio.h>

int main(int argc) {
	char* p = malloc(4);
	if (p == NULL) {
		return 1;
	}
	switch (argc) {
	case 1:
		free(p);
		return 0;
	case 2:
		*p = 'x';
		break;
	default:
		break;
	}
	printf("%d\n", argc);
	free(p);
	return 0;
}
