// ok:
/* An unannotated function-pointer type is an unchecked handoff. */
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
