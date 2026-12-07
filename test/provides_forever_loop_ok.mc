// ok:
// Code after a loop that never exits is unreachable; no leak at function end.

#include <stdlib.h>

[[provides]] char* mk() {
	return malloc(4);
}

int main(int argc) {
	char* p = mk();
	for (;;) {
		if (argc > 0) {
			free(p);
			return 0;
		}
		argc++;
	}
}
