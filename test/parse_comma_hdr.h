/* Header comma expressions must keep LHS side effects. */
static inline int parse_comma_side(int* p) {
	return (*p = 1, 2);
}
