/* Object-level const: read, bind const T*, reject stores (see *_fail.mc). */
struct S {
	const int x;
};

int main() {
	const int a = 1;
	const int* p = &a;
	S s = { 7 };
	const int* fp = &s.x;
	int sum = a + s.x + *p + *fp;
	if (sum != 16) {
		return 1;
	}
	/* Header rebind still allowed for element-const ranged. */
	const char[..] v = "ab";
	if (len(v) != 2) {
		return 2;
	}
	v = "cd";
	if (len(v) != 2 || v[0] != 'c') {
		return 3;
	}
	return 0;
}
