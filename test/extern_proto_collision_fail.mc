// fail: F:conflicts with a foreign declaration

extern int same_name(int x);

int same_name(int x) {
	return x;
}
