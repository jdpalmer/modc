// fail: F:field 'widget' is static (package-private)

#include "pkg_encap"

int main() {
	Window w = { 0 };
	w.id = 1;
	w.widget = 0;
	return 0;
}
