// ok:
#include <stdlib.h>

struct Box {
	char* value;
};

void ordinary(char* p) {
	(void)p;
}

void dispose([[releases]] char* p) {
	free(p);
}

([[provides]] char*, bool) pair() {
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
	dispose(p);
}

void tuple_owned() {
	auto (p, ok) = pair();
	if (!ok) {
		return;
	}
	free(p);
}

void independent_branches(char* p, bool condition) {
	if (condition) {
		free(p);
	} else {
		*p = 'x';
	}
}

void unevaluated([[releases]] char* p) {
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
