// fail: F:left operand of assignment is not a modifiable lvalue

struct S {
	const int x;
};

int bump(const int n) {
	n = n + 1;
	return n;
}

int main() {
	const int a = 1;
	S s = { 1 };
	int y = a + s.x;
	a = 3;
	s.x = 2;
	return bump(y);
}
