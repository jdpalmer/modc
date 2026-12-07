// fail: F:type size overflows

struct ArrOvflElem {
	char b[16];
};

typedef struct ArrOvflElem ArrOvflRow[0x10000001];

int main() {
	(void)sizeof(ArrOvflRow);
	return 0;
}
