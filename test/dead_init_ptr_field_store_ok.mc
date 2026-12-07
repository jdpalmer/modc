// ok:
// Storing through p.x reads the pointer p, so p's initializer is used.

#include <stdio.h>

struct Pt {
	int x;
};

int main() {
	Pt pt = { 0 };
	Pt* p = &pt;
	p.x = 3;
	printf("%d\n", pt.x);
	return 0;
}
