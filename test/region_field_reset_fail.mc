// fail: F:use of released value

int g = 0;

struct Reg {
	int* base;
};

struct Box {
	int* p;
};

int* ([[region]] [[borrows]] Reg* r).bump() {
	return r.base;
}

void ([[releases]] Reg* r).reset() {
	(void)r;
}

/* Region view stored in a field must die with the region. */
int bad_field_reset() {
	Reg r = { &g };
	int* q = r.bump();
	Box b = { .p = q };
	r.reset();
	int x = *b.p;
	return x;
}

int main() {
	return bad_field_reset();
}
