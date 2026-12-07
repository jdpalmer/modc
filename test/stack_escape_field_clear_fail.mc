// fail: F:stack address escapes this function
// A non-pointer field store must not clear stack taint on the aggregate.

#include <stddef.h>

struct Pair {
	int* p;
	int n;
};

int* bad() {
	int x = 0;
	Pair s = { NULL, 1 };
	(void)s.n;
	s.p = &x;
	s.n = 0;
	return s.p;
}

int main() {
	(void)bad();
	return 0;
}
