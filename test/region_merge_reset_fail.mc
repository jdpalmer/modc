// fail: F:use of released value

int g0 = 0;
int g1 = 1;

struct Reg {
	int* base;
};

int* ([[region]] [[borrows]] Reg* r).bump() {
	return r.base;
}

void ([[releases]] Reg* r).reset() {
	(void)r;
}

/* Ternary merge of two region views; resetting either must invalidate p. */
int bad_merge_reset(int c) {
	Reg r0 = { &g0 };
	Reg r1 = { &g1 };
	int* a = r0.bump();
	int* b = r1.bump();
	int* p = c ? a : b;
	r0.reset();
	int x = *p;
	return x;
}

int main() {
	return bad_merge_reset(1);
}
