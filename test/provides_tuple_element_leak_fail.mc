// fail: F:owned value 'p' never released or retained
#include <stdlib.h>

([[provides]] char*, bool) make() {
	return (malloc(4), true);
}

void leak() {
	auto (p, ok) = make();
	(void)ok;
	(void)*p;
}
