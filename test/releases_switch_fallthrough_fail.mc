// fail: F:use of released value 'p'
// Explicit fallthrough carries the previous case's release into the next.

#include <stdlib.h>

int main(int argc) {
	char* p = malloc(4);
	switch (argc) {
	case 1:
		free(p);
		[[fallthrough]];
	case 2:
		*p = 'x';
		break;
	default:
		break;
	}
	return 0;
}
