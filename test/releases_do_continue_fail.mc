// fail: F:use of released value 'p'
// A continue in a do loop reaches its condition after the release.

#include <stdlib.h>

void release(char* p) {
	do {
		free(p);
		continue;
	} while (*p);
}
