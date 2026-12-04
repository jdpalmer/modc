// fail: F:conflicts with a package function

int same_name(int x) {
	return x;
}

extern int same_name(int x);
