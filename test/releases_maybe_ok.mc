// ok:

#include <stdlib.h>

struct Item {
	int value;
};

void maybe_dispose([[releases?]] char* p, bool dispose) {
	if (dispose) {
		free(p);
	}
}

void wrapper([[releases?]] char* p) {
	maybe_dispose(p, true);
}

void ([[releases?]] Item* item).maybe_destroy(bool dispose) {
	if (dispose) {
		free(item);
	}
}

void defer_dispose([[releases?]] char* p) {
	defer maybe_dispose(p, true);
}
