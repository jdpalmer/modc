// ok:
#include <stdlib.h>

([[provides]] char*, bool) make(bool ok) {
	if (!ok) {
		return (NULL, false);
	}
	return (malloc(4), true);
}

void use() {
	auto (p, ok) = make(true);
	if (!ok) {
		return;
	}
	defer free(p);
	*p = 'x';
}
