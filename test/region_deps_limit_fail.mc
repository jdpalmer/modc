// fail: F:too many region dependencies

int g = 0;

struct Reg {
	int* base;
};

int* ([[region]] [[borrows]] Reg* r).bump() {
	return r.base;
}

int* pick([[borrows]] int* a, [[borrows]] int* b, [[borrows]] int* d, [[borrows]] int* e, [[borrows]] int* f, int which) {
	if (which == 0) {
		return a;
	}
	if (which == 1) {
		return b;
	}
	if (which == 2) {
		return d;
	}
	if (which == 3) {
		return e;
	}
	return f;
}

int too_many(int which) {
	Reg r0 = { &g };
	Reg r1 = { &g };
	Reg r2 = { &g };
	Reg r3 = { &g };
	Reg r4 = { &g };
	int* a = r0.bump();
	int* b = r1.bump();
	int* d = r2.bump();
	int* e = r3.bump();
	int* f = r4.bump();
	int* p = pick(a, b, d, e, f, which);
	(void)p;
	return 0;
}

int main() {
	return too_many(0);
}
