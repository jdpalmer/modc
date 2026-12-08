// fail: F:undeclared identifier log_hidden

#include "pkg_log"

int bad() {
	return log_hidden();
}
