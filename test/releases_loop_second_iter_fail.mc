// fail: F:use of released value 'p'
// A release late in the body reaches uses at the top of the next iteration.

#include <stdlib.h>

int main(int argc) {
	char* p = malloc(4);
	while (argc > 5) {
		*p = 'x';
		free(p);
	}
	return 0;
}
