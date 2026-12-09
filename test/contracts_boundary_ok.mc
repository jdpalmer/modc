// ok:
#include <stdlib.h>

struct Box {
	char* value;
};

void ordinary(char* p) {
	(void)p;
}

void maybe_dispose([[releases?]] char* p) {
	free(p);
}

[[provides]] (char*, bool) pair() {
	return (malloc(4), true);
}

void unchecked_handoffs() {
	char* p = malloc(4);
	char* alias = p;
	free(alias);
	char* q = malloc(4);
	Box b = { q };
	free(b.value);
	char* r = malloc(4);
	ordinary(r);
	free(r);
}

void unchecked_parameter(char* p) {
	maybe_dispose(p);
}

void unchecked_tuple() {
	auto (p, ok) = pair();
	(void)p;
	(void)ok;
}

void independent_branches([[releases?]] char* p, bool condition) {
	if (condition) {
		free(p);
	} else {
		*p = 'x';
	}
}

void unevaluated([[releases?]] char* p) {
	free(p);
	(void)sizeof(*p);
}

void resize() {
	char* p = malloc(4);
	char* next = realloc(p, 8);
	if (next == NULL) {
		free(p);
		return;
	}
	free(next);
}
