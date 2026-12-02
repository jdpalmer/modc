#include <stdio.h>

/* sum of a and b */
int add(int a, int b) {
	if (a > b) {
		return a;
	} else {
		return b;
	}
}

int mul(int* p, int n) {
	int i;
	int s;
	s = 0;
	for (i = 0; i < n; i++) {
		s = s + p[i];
	}
	return s;
}

enum { One = 1 };
enum Color {
	Red = 1,
	Green = 2,
	Blue = 3
};
enum : uint32_t {
	FlagA = 1,
	FlagB = 2,
	FlagC = 3
};
enum Hue : uint8_t {
	HueRed,
	HueGreen,
	HueBlue
};
union U { int x; };
union V {
	int a;
	char b;
};
static int z = { 0 };
static int zs[3] = {
	1,
	2,
	3
};
Point nest = {
	{
		1,
		2
	},
	{
		3,
		4
	}
};
Fs* blob = NULL;
static Fs* p = NULL;
Fs** q = NULL;
char[..]* s = NULL;
[[provides]] (Reader, bool) reader_open(const char[..] path, unsigned flags);
void take([[retains]] File* f, size_t cap);
void ([[releases]] File* f).close();
[[nodiscard]] int foo(void);
#ifdef X
int* skip = NULL;
#else
FsFd* after_else = NULL;
#endif
#include <stdio.h>
FILE* after_include(void);
int unary_and(char* p) {
	return p != NULL && *p != 0;
}
int unary_or(char* t) {
	if (t == NULL || *t == 0) {
		return 1;
	}
	return 0;
}
void assign_cast(void) {
	x ^= (uint64_t)getpid() << 16;
	x += (int)y;
}
(char[..], bool) path_join([[region]] Pool* p, const char[..] a, const char[..] b);
size_t align_up(size_t off, size_t align) {
	return (off + align - 1) & ~(align - 1);
}
int after_paren_ops(void) {
	return (a + b) * c + (int)*p + (Fs*)q;
}
void* mul_arg(size_t n, size_t elemsz) {
	return malloc(n * elemsz);
}
int multi_param(Fs* r, Pool* p);
size_t tern(void) {
	size_t n = src ? src.len : 0;
	return n;
}
typedef struct {
	void* ptr;
	size_t len;
	size_t cap;
} __modc_slice;
typedef enum {
	EA,
	EB
} EnumName;
do {
	x++;
} while (x < 3);
if (p == NULL) {
	return 0;
}
while (done < want) {
	done++;
}
Listener ln = { .native = blob };
int a[2] = { [1] = 9 };
#pragma modc c_libs(ws2_32)
#pragma modc c_sources(shim/add_one.c)
const? char[..] (const? char[..] s).trim();
(int)sizeof(buf);
(size_t)-1;
TagEntry* p = &(TagEntry){ .x = 1 };
bool (const char[..] p).is_abs();
NetParsed* out;
for (; *p; p++) {
}
r.base ? *r.base : 0;
size_t emit = ranged(p + done, rem).complete_len();
bool (const char[..] p).is_abs();
