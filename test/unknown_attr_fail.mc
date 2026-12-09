// fail: F:unknown attribute 'unrecognized_lifetime'
// fail: F:unknown attribute 'another_unknown'
void f([[unrecognized_lifetime]] int* p) {
	(void)p;
}

void indirect(void(*fn)([[another_unknown]] int*)) {
	int n = 0;
	fn(&n);
}
