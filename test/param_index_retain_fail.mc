// fail: F:passing stack address to [[retains]] parameter

int* saved;

void save_second(int first, [[retains]] int* second) {
	(void)first;
	saved = second;
}

void forward_second(int first, [[retains]] int* second) {
	save_second(first, second);
}

void bad() {
	int local = 0;
	forward_second(1, &local);
}
