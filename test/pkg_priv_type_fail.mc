// fail: F:undeclared identifier Priv

#include "pkg_priv"

int bad() {
	Priv p = { 0 };
	(void)p;
	return 0;
}
