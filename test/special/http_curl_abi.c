#include <curl/curl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define pthread_once modc_pthread_once
#define curl_global_init modc_curl_global_init
#define curl_global_cleanup modc_curl_global_cleanup
#define curl_version_info modc_curl_version_info
#define curl_easy_init modc_curl_easy_init
#define curl_easy_cleanup modc_curl_easy_cleanup
#define curl_easy_reset modc_curl_easy_reset
#undef curl_easy_setopt
#undef curl_easy_getinfo
#define curl_easy_setopt modc_curl_easy_setopt
#define curl_easy_getinfo modc_curl_easy_getinfo
#define curl_easy_perform modc_curl_easy_perform
#define curl_easy_strerror modc_curl_easy_strerror
#define curl_slist_append modc_curl_slist_append
#define curl_slist_free_all modc_curl_slist_free_all
#include "http-curl-declarations.h"

_Static_assert(sizeof(long long) == sizeof(long) && _Alignof(long long) == _Alignof(long), "curl long");
_Static_assert(sizeof(long long) == sizeof(curl_off_t) && _Alignof(long long) == _Alignof(curl_off_t), "curl_off_t");
_Static_assert(sizeof(MODC_HTTP_ONCE) == sizeof(pthread_once_t), "pthread once");
_Static_assert(_Alignof(MODC_HTTP_ONCE) == _Alignof(pthread_once_t), "pthread once alignment");
_Static_assert(offsetof(struct ModcCurlVersion, features) == offsetof(curl_version_info_data, features), "features offset");
_Static_assert(offsetof(struct ModcCurlVersion, version_num) == offsetof(curl_version_info_data, version_num), "version offset");
_Static_assert(sizeof(struct ModcCurlList) == sizeof(struct curl_slist), "slist");
_Static_assert(__builtin_types_compatible_p(__typeof__(&http_curl_body), curl_write_callback), "callback");
_Static_assert(__builtin_types_compatible_p(__typeof__(&http_curl_header), curl_write_callback), "header callback");
#define MATCH_CONSTANT(actual, expected) _Static_assert((int)(actual) == (int)(expected), #actual)
MATCH_CONSTANT(CurlWriteData, CURLOPT_WRITEDATA);
MATCH_CONSTANT(CurlUrl, CURLOPT_URL);
MATCH_CONSTANT(CurlProxy, CURLOPT_PROXY);
MATCH_CONSTANT(CurlWriteFunction, CURLOPT_WRITEFUNCTION);
MATCH_CONSTANT(CurlPostFields, CURLOPT_POSTFIELDS);
MATCH_CONSTANT(CurlLowSpeedLimit, CURLOPT_LOW_SPEED_LIMIT);
MATCH_CONSTANT(CurlLowSpeedTime, CURLOPT_LOW_SPEED_TIME);
MATCH_CONSTANT(CurlHeaders, CURLOPT_HTTPHEADER);
MATCH_CONSTANT(CurlHeaderData, CURLOPT_HEADERDATA);
MATCH_CONSTANT(CurlCustomRequest, CURLOPT_CUSTOMREQUEST);
MATCH_CONSTANT(CurlNoBody, CURLOPT_NOBODY);
MATCH_CONSTANT(CurlNetrc, CURLOPT_NETRC);
MATCH_CONSTANT(CurlFollow, CURLOPT_FOLLOWLOCATION);
MATCH_CONSTANT(CurlVerifyPeer, CURLOPT_SSL_VERIFYPEER);
MATCH_CONSTANT(CurlHeaderFunction, CURLOPT_HEADERFUNCTION);
MATCH_CONSTANT(CurlVerifyHost, CURLOPT_SSL_VERIFYHOST);
MATCH_CONSTANT(CurlNoSignal, CURLOPT_NOSIGNAL);
MATCH_CONSTANT(CurlConnectTimeout, CURLOPT_CONNECTTIMEOUT_MS);
MATCH_CONSTANT(CurlContentDecoding, CURLOPT_HTTP_CONTENT_DECODING);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
MATCH_CONSTANT(CurlProtocols, CURLOPT_PROTOCOLS);
#pragma GCC diagnostic pop
MATCH_CONSTANT(CurlPostFieldsSize, CURLOPT_POSTFIELDSIZE_LARGE);
MATCH_CONSTANT(CurlResponseCode, CURLINFO_RESPONSE_CODE);
MATCH_CONSTANT(CurlThreadSafe, CURL_VERSION_THREADSAFE);

int main(void)
{
	pthread_once_t expected = PTHREAD_ONCE_INIT;
#ifdef __APPLE__
	MODC_HTTP_ONCE actual = { 0x30b1bcba, { 0 } };
#else
	MODC_HTTP_ONCE actual = 0;
#endif
	return memcmp(&expected, &actual, sizeof actual) != 0;
}
