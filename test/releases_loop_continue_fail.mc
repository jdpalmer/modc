// fail: F:use of released value 'p'
// A release followed by continue reaches the for step and the next iteration.

#include <stdlib.h>

void release(char* p, int n) {
	for (int i = 0; i < n; *p = 'x') {
		free(p);
		continue;
	}
}
