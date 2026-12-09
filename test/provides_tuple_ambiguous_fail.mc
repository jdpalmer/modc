// fail: F:[[provides]] on a tuple return is ambiguous

[[provides]] (char*, bool) bad() {
	return (NULL, false);
}
