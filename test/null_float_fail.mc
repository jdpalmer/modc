// fail: F:implicit conversion

int main() {
	void *p = 1.0;
	(void)p;
	return 0;
}
