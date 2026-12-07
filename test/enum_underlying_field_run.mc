/* Enum fields, elements and pointees take their underlying width in aggregates. */
#include <assert.h>
#include <stdint.h>

enum Wide : int64_t { WLo = -1, WHi = 5000000000L };
enum Small : uint8_t { SmA = 1, SmB = 255 };

struct Rec {
	Wide w;
	Small s;
	int tail;
};

int main() {
	Rec r = { WHi, SmB, 7 };
	Rec* p = &r;
	Small arr[3] = { SmA, SmB, SmA };
	Wide* pw = &r.w;

	assert(sizeof(Rec) == 16);
	assert(r.w == WHi);
	assert(r.s == SmB);
	assert(r.tail == 7);
	assert(p.w == WHi);
	assert(*pw == WHi);
	assert(arr[1] == SmB);
	assert(arr[0] == SmA);
	return 0;
}
