// fail: F:owned value 'p' never released or retained

[[provides]] extern void* foreign_alloc();
#include "extern_plain_hdr.h"

void bad() {
	void* p = foreign_alloc();
	(void)p;
}
