/* #embed char[..] as method receiver (by-value T[..] arg) must not emit =@ copy. */
#include <str>

#include <assert.h>

const char[..] app_version =
#embed "embed_data/version.txt"
;

int main() {
	const char[..] ver = app_version.chomp();
	assert(len(app_version) == 8);
	/* "26.12.0\n" */
	assert(len(ver) == 7);
	assert(ver[0] == '2' && ver[6] == '0');
	{
		const char[..] copy = app_version;
		assert(len(copy) == 8);
	}
	return 0;
}
