// Cryptographically secure OS entropy. Not a PRNG and not libc rand().
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum {
	RandOk = 0,
	RandInvalid = 1,
	RandUnavailable = 2
};

#ifdef _WIN32
#pragma modc c_libs(bcrypt)
#include <windows.h>
/* BCryptGenRandom — avoid pulling bcrypt.h through the hermetic set. */
extern long BCryptGenRandom(void* algorithm, unsigned char* buf, unsigned long size, unsigned long flags);
enum {
	RandBcryptSystemPreferred = 0x00000002
};
#else
/* getentropy(2): max 256 bytes per call; 0 on success. */
extern int getentropy(void* buf, size_t buflen);
enum {
	RandGetentropyMax = 256
};
#endif

// Fill dest with OS entropy. Empty dest succeeds. Failures leave dest unspecified.
int rand_read(uint8_t[..] dest) {
	if (len(dest) != 0 && ptr(dest) == NULL) {
		return RandInvalid;
	}
	if (len(dest) == 0) {
		return RandOk;
	}
#ifdef _WIN32
	if (len(dest) > 0xffffffffu) {
		return RandInvalid;
	}
	if (BCryptGenRandom(NULL, ptr(dest), (unsigned long)len(dest), RandBcryptSystemPreferred) != 0) {
		return RandUnavailable;
	}
	return RandOk;
#else
	{
		size_t off = 0;
		while (off < len(dest)) {
			size_t n = len(dest) - off;
			if (n > RandGetentropyMax) {
				n = RandGetentropyMax;
			}
			if (getentropy(ptr(dest) + off, n) != 0) {
				return RandUnavailable;
			}
			off = off + n;
		}
		return RandOk;
	}
#endif
}

// Allocate n random bytes in p. On failure returns an empty slice and an error.
(uint8_t[..], int) rand_bytes([[region]] Pool* p, size_t n) {
	uint8_t[..] empty = {
		0
	};
	if (p == NULL) {
		return (empty, RandInvalid);
	}
	if (n == 0) {
		return (empty, RandOk);
	}
	uint8_t[..] buf = p.alloc(uint8_t, n);
	if (ptr(buf) == NULL || len(buf) != n) {
		return (empty, RandUnavailable);
	}
	int err = rand_read(buf);
	if (err != RandOk) {
		return (empty, err);
	}
	return (buf, RandOk);
}
