// fail: F:cannot cast to aggregate

struct S {
	int x;
};

int main() {
	int x = 0;
	struct S s = (struct S)x;
	(void)s;
	return 0;
}
