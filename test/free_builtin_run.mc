/* Builtin free for alloc(T) and alloc(T, n) — no stdlib include. */
#include <assert.h>
#include <stddef.h>

struct Tiger {
	int x;
	int y;
};

int main() {
	Tiger* z = alloc(Tiger);
	assert(z != NULL);
	z.x = 2;
	z.y = 3;
	free(z);

	int[..] buf = alloc(int, 4);
	assert(ptr(buf) != NULL);
	buf[0] = 1;
	free(buf);
	assert(ptr(buf) == NULL);
	assert(len(buf) == 0);
	return 0;
}
