// fail: F:unknown type 'Priv'

#include "pkg_priv"

int bad() {
	Priv p = { 0 };
	(void)p;
	return 0;
}
