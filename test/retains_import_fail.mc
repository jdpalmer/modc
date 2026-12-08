// fail: F:passing stack address to [[retains]] parameter 'p' of 'pkg_retain_keep'

#include "pkg_retain"

int bad() {
	int x = 0;
	pkg_retain_keep(&x);
	return 0;
}
