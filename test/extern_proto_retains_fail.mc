// fail: F:passing stack address to [[retains]] parameter

extern void foreign_keep([[retains]] int* value);

void bad() {
	int local = 0;
	foreign_keep(&local);
}
