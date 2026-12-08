// fail: F:undeclared identifier PrivCap

#include "pkg_priv"

int bad() {
	return PrivCap;
}
