/* C23 enum underlying types: anon flags are unsigned; tagged stay distinct. */
#include <assert.h>
#include <stdint.h>

enum : uint32_t {
	FlagA = 0x01000000u,
	FlagB = 0x08000000u,
	FlagKey = 0x10000005u
};

enum Color : uint8_t {
	COLOR_RED,
	COLOR_GREEN = 200,
	COLOR_BLUE
};

void bind_key(uint32_t k) {
	(void)k;
}

int main() {
	uint32_t k = 0;

	bind_key(FlagA | FlagKey);
	bind_key(FlagB | (uint32_t)'A');
	k &= ~FlagB;
	k |= FlagA | FlagB;
	assert((FlagA | FlagB) == (0x01000000u | 0x08000000u));
	assert(COLOR_GREEN == (Color)200);
	assert(COLOR_BLUE == (Color)201);
	assert((int)COLOR_RED == 0);
	assert(sizeof(Color) == 1);
	return 0;
}
