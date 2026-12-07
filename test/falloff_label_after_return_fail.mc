// fail: F:control reaches end of non-void function

int bad(int c) {
	if (c) {
		goto tail;
	}
	return 1;
tail:
	c++;
}

int main() {
	return bad(0);
}
