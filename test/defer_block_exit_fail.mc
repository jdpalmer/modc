// fail: F:use of released value 'p'
// A defer in an inner block releases at that block's exit.

#include <stdlib.h>

int main() {
	char* p = malloc(4);
	{
		defer free(p);
		*p = 'x';
	}
	*p = 'y';
	return 0;
}
