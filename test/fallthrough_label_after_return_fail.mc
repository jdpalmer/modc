// fail: F:implicit fallthrough

int pick(int x) {
	switch (x) {
	case 1:
		if (x > 0) {
			goto again;
		}
		return 1;
	again:
		x++;
	case 2:
		return 2;
	default:
		return 0;
	}
}

int main() {
	return pick(1);
}
