// fail: F:no field named

struct S {
	int x;
};

int main() {
	struct S a[3] = {{0}, {0}, {0}};
	a.x = 1;
	return a[0].x;
}
