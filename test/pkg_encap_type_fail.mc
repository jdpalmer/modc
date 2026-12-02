// fail: F:undeclared identifier FakeWidget

import "pkg_encap";

int main() {
	FakeWidget* p;
	p = 0;
	return p != 0 ? 1 : 0;
}
