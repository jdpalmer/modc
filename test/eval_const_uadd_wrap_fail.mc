// fail: F:array size must be a positive

int main() {
	int a[0xffffffffu + 1u];
	(void)a;
	return 0;
}
