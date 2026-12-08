/* Intentional panic; must exit non-zero with a message. */
#include <crash>

int main() {
	panic("test-panic");
	return 0;
}
