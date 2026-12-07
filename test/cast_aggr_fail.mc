// fail: F:cannot cast from aggregate

struct S {
	int x;
};

int main() {
	struct S s = {1};
	return (int)s;
}
