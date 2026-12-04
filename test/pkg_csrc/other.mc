extern int c_add_one(int x);

int pkg_add_two(int x) {
	return c_add_one(c_add_one(x));
}
