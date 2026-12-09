// fail: F:implicit conversion from pointer to pointer requires a cast

int main() {
	const int a = 1;
	int* q = &a;
	return q == 0 ? 0 : a;
}
