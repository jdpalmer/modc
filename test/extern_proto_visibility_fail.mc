// fail: F:undeclared identifier c_add_one

import "pkg_csrc";

int main() {
	return c_add_one(1);
}
