/* Fixed-underlying enums must load/store and pass at their underlying width. */
#include <assert.h>
#include <stdint.h>

enum Small : uint8_t { SmA = 1, SmB = 255 };
enum Wide : int64_t { WLo = -1, WHi = 5000000000L };

struct Box {
	Small s;
	uint8_t pad[3];
};

Small small_echo(Small s) {
	return s;
}

Wide wide_echo(Wide w) {
	return w;
}

int main() {
	Box b = { SmA, { 255, 255, 255 } };

	b.s = SmB;
	assert(b.s == SmB);
	assert(small_echo(SmB) == SmB);
	assert(wide_echo(WHi) == WHi);
	assert(wide_echo(WLo) == WLo);
	return 0;
}
