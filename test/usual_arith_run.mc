/* run: 0 — usual arith signed/unsigned same-width → unsigned result. */
#include "usual_arith_run.h"

int main() {
	if (ul_ll_is_unsigned() != 1) {
		return 1;
	}
	return 0;
}
