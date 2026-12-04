#include <stdlib.h>

/* Test-only interposition: configure a disposable CA without modifying trust. */
#ifdef __APPLE__
extern int curl_easy_setopt(void *, int, ...);
extern int curl_easy_perform(void *);

static int test_perform(void *handle)
{
	const char *ca = getenv("MODC_HTTP_TEST_CA");
	if (!ca || curl_easy_setopt(handle, 10065, ca) != 0)
		return 2;
	return curl_easy_perform(handle);
}

__attribute__((used)) static const struct {
	const void *replacement;
	const void *original;
} interpose __attribute__((section("__DATA,__interpose"))) = {
	(const void *)test_perform, (const void *)curl_easy_perform
};
#else
#include <dlfcn.h>

int curl_easy_perform(void *handle)
{
	const char *ca = getenv("MODC_HTTP_TEST_CA");
	int (*setopt)(void *, int, ...) = dlsym(RTLD_NEXT, "curl_easy_setopt");
	int (*perform)(void *) = dlsym(RTLD_NEXT, "curl_easy_perform");
	if (!ca || !setopt || !perform || setopt(handle, 10065, ca) != 0)
		return 2;
	return perform(handle);
}
#endif
