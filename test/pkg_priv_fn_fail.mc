// fail: F:undeclared identifier priv_add

#include "pkg_priv"

int bad() {
	return priv_add(1, 2);
}
