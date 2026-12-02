// fail: F:owned value
/* Indirect calls do not apply [[releases]] / [[provides]] (see safety.md).
 * Ownership from make() is not discharged by fr(p), so the checker still
 * reports an unreleased owned value. Prefer a direct call for contracts. */
#include <stdlib.h>

[[provides]] char* make() {
	return malloc(1);
}

void take([[releases]] char* p) {
	free(p);
}

int main() {
	void(*fr)(char*) = &take;
	char* p = make();
	fr(p);
	return 0;
}
