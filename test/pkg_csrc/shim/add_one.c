#include "add_one.h"
#include <stdarg.h>

int c_add_one(int x) { return x + 1; }

int c_apply(int (*fn)(int), int x) { return fn(x); }

int c_sum(int count, ...) {
	va_list ap;
	int sum = 0;
	int i;

	va_start(ap, count);
	for (i = 0; i < count; i++)
		sum += va_arg(ap, int);
	va_end(ap);
	return sum;
}
