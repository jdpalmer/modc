#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <rand>

int main() {
	assert(rand_read(ranged((uint8_t*)0, 0)) == RandOk);
	assert(rand_read(ranged((uint8_t*)0, 1)) == RandInvalid);

	uint8_t a[64] = {
		0
	};
	uint8_t b[64] = {
		0
	};
	assert(rand_read(ranged(a, 64)) == RandOk);
	assert(rand_read(ranged(b, 64)) == RandOk);
	/* Extremely unlikely identical 64-byte draws. */
	assert(memcmp(a, b, 64) != 0);

	uint8_t zero[64] = {
		0
	};
	/* Also unlikely to be all zeros. */
	assert(memcmp(a, zero, 64) != 0);

	pool p {
		auto (empty, eerr) = rand_bytes(&p, 0);
		assert(eerr == RandOk && len(empty) == 0);
		auto (buf, err) = rand_bytes(&p, 32);
		assert(err == RandOk && len(buf) == 32);
		auto (big, berr) = rand_bytes(&p, 512);
		assert(berr == RandOk && len(big) == 512);
	}
	{
		auto (_, null_err) = rand_bytes(NULL, 8);
		assert(null_err == RandInvalid);
	}
	return 0;
}
