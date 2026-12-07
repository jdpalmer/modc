/* run: 0 — fixed-underlying enum promotes to underlying width in headers. */
#include "enum_promote_run.h"

int main() {
	if (add1(A) != (1L << 40) + 1) {
		return 1;
	}
	return 0;
}
