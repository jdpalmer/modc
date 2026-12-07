// fail: F:enum underlying type must be an integer type
// int64_t is not declared (no <stdint.h>), so the fixed type cannot resolve.

enum Wide : int64_t { Lo = 1, Hi = 2 };

int main() {
	return Hi;
}
