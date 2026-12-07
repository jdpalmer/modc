/* run: 0 — header comma operator evaluates the LHS. */
#include "parse_comma_hdr.h"

int main() {
	int x = 0;
	int y = parse_comma_side(&x);
	if (x != 1) {
		return 1;
	}
	if (y != 2) {
		return 2;
	}
	return 0;
}
