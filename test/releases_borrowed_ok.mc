// ok:

#include <stdlib.h>

struct Holder {
	char* data;
};

void dispose([[releases]] char* p) {
	free(p);
}

void retain_then_dispose([[retains]] char* p) {
	free(p);
}

void dispose_field(Holder* h) {
	free(h.data);
}

void release_null(char* p) {
	if (p == NULL) {
		free(p);
	}
}

void release_null_after_return(char* p) {
	if (p != NULL) {
		return;
	}
	free(p);
}

void replace(char* p) {
	p = malloc(4);
	free(p);
}

void replace_alias(char* p) {
	char* alias = p;
	if (alias == NULL) {
		return;
	}
	alias = malloc(4);
	free(alias);
}

void return_borrowed_branch(char* p, bool choose) {
	char* alias = p;
	if (choose) {
		return;
	} else {
		alias = malloc(4);
	}
	free(alias);
}
