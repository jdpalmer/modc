// fail: F:unknown attribute 'unrecognized_lifetime'
// fail: F:unknown attribute 'another_unknown'
// fail: F:unknown attribute 'releases?'
void f([[unrecognized_lifetime]] int* p) {
	(void)p;
}

void indirect(void(*fn)([[another_unknown]] int*)) {
	int n = 0;
	fn(&n);
}

void maybe([[releases?]] char* p) {
	(void)p;
}
