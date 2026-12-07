// ok:
// A case range spanning more than INT64_MAX must not overflow the span check
// and expand billions of enum case values.

#include <stdint.h>

enum Wide : int64_t { Lo = -9223372036854775807L - 1, Hi = 0 };

int pick(Wide e) {
	switch (e) {
	default:
		return 0;
	case Lo .. Hi:
		return 1;
	}
}

int main() {
	return pick(Hi);
}
