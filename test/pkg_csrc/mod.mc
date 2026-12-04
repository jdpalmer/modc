#pragma modc c_sources(shim/add_one.c)

extern int c_add_one(int x);
extern int c_apply(int(*fn)(int), int x);
extern int c_sum(int count, ...);

int pkg_add_one(int x) {
	return c_add_one(x);
}

static int plus_three(int x) {
	return x + 3;
}

int pkg_call_foreign(int x) {
	return c_apply(plus_three, x) + c_sum(2, 1, 2);
}
