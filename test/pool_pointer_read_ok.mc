int value;
int* saved;
extern void keep([[retains]] int* p);

void use(int* p) {
	(void)p;
}

int copy_scalar() {
	pool p {
		int*[..] tmp = p.alloc(int*, 1);
		tmp[0] = &value;
		use(tmp[0]);
		int* number = p.alloc(int);
		*number = 42;
		return*number;
	}
}

void save_direct() {
	saved = &value;
}

void rebind_before_retaining() {
	pool p {
		int*[..] tmp = p.alloc(int*, 1);
		tmp[0] = &value;
		int* alias = tmp[0];
		use(alias);
		alias = &value;
		saved = alias;
		keep(alias);
	}
}
