/* Header so unsigned long / long long are allowed. */
static int ul_ll_is_unsigned(void) {
	unsigned long ul = 1UL << 63;
	long long ll = 0;

	/* C LP64: result is unsigned long long → comparison is unsigned → false. */
	if ((ul + ll) < 0) {
		return 0; /* signed result — bug */
	}
	return 1;
}
