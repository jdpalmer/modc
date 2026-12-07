// fail: F:expected ';'
/* Bad member tokens must not spin until MaxErr. */
struct S { 123; };
int main() {
	return 0;
}
