// ok:
// A forward goto may skip declarations and defers in blocks that close before the label.

#include <stdio.h>

int work(int err) {
	if (err) {
		goto done;
	}
	{
		int tmp = 1;
		defer printf("leave\n");
		printf("%d\n", tmp);
	}
done:
	return 0;
}

int main() {
	return work(0);
}
