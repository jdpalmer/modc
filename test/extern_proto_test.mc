extern int abs(int value);
#include <stdlib.h>
extern int abs(int value);

int main() {
	return abs(-42) == 42 ? 0 : 1;
}
