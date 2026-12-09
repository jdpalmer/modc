// fail: F:[[provides]] requires a pointer, T[..], or aggregate return

[[provides]] int bad() {
	return 0;
}

int main() {
	return 0;
}
