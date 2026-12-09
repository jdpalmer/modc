// ok:
// Returning after release cannot send the released value around the loop.

#include <stdlib.h>

void for_return([[retains]] char* p, int n) {
	for (int i = 0; i < n; i++) {
		if (*p != 'x') {
			continue;
		}
		free(p);
		return;
	}
}

void while_return([[retains]] char* p) {
	while (*p) {
		if (*p != 'x') {
			continue;
		}
		free(p);
		return;
	}
}

void do_return([[retains]] char* p, int n) {
	do {
		if (n > 0) {
			n--;
			continue;
		}
		free(p);
		return;
	} while (*p);
}

void for_step_return([[retains]] char* p, int n) {
	for (int i = 0; i < n; *p = 'x') {
		if (i == 0) {
			i++;
			continue;
		}
		free(p);
		return;
	}
}

void for_step_break([[retains]] char* p, int n) {
	for (int i = 0; i < n; *p = 'x') {
		free(p);
		break;
	}
}

void do_break([[retains]] char* p) {
	do {
		free(p);
		break;
	} while (*p);
}
