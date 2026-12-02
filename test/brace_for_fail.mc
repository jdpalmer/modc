// fail: F:%C requires braces around for body

int bad_for(int n) {
	int i = { 0 };
	int s = { 0 };
	s = 0;
	for (i = 0; i < n; i++) s = s + i;
	return s;
}
