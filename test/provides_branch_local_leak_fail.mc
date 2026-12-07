// fail: F:owned value 'q' never released or retained
// An owned local declared in a returning branch is leaked at that return.

#include <stdlib.h>
#include <stdio.h>

[[provides]] char* make() {
	return malloc(4);
}

int main(int argc) {
	if (argc > 5) {
		char* q = make();
		printf("%p\n", (void*)q);
		return 1;
	}
	return 0;
}
