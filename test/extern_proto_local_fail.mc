// fail: F:function prototypes are not allowed

int main() {
	extern int abs(int value);
	return abs(-1);
}
