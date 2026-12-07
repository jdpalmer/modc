/* run: 0 — compound literals take .field and [i] postfix. */
struct Point {
	int x;
	int y;
};

int main() {
	if ((struct Point){ 1, 2 }.x != 1) {
		return 1;
	}
	if ((struct Point){ 1, 2 }.y != 2) {
		return 2;
	}
	if ((int[2]){ 10, 20 }[0] != 10) {
		return 3;
	}
	if ((int[2]){ 10, 20 }[1] != 20) {
		return 4;
	}
	return 0;
}
