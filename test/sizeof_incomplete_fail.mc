// fail: F:sizeof of incomplete type

struct S;

int main() {
	return (int)sizeof(struct S);
}
