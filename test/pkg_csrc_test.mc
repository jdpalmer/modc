#include "pkg_csrc"

int main() {
	return pkg_add_one(41) == 42 && pkg_add_two(40) == 42 && pkg_call_foreign(36) == 42 ? 0 : 1;
}
