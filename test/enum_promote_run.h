enum Big : long long { A = 1L << 40 };

static long long add1(enum Big e) {
	return e + 1;
}
