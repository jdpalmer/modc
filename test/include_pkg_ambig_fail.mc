// fail: F:ambiguous #include
// fail: flags: -M$ROOT/test -I$ROOT/test/include_headers

#include <include_pkg_ambig>

int main() {
	return 0;
}
