#include <windows.h>
#include <winhttp.h>
#include <stdint.h>

#define WinHttpOpen modc_WinHttpOpen
#define WinHttpConnect modc_WinHttpConnect
#define WinHttpOpenRequest modc_WinHttpOpenRequest
#define WinHttpSetTimeouts modc_WinHttpSetTimeouts
#define WinHttpSetOption modc_WinHttpSetOption
#define WinHttpAddRequestHeaders modc_WinHttpAddRequestHeaders
#define WinHttpSendRequest modc_WinHttpSendRequest
#define WinHttpReceiveResponse modc_WinHttpReceiveResponse
#define WinHttpQueryHeaders modc_WinHttpQueryHeaders
#define WinHttpReadData modc_WinHttpReadData
#define WinHttpCloseHandle modc_WinHttpCloseHandle
#define WinHttpSetStatusCallback modc_WinHttpSetStatusCallback
#define CreateEventW modc_CreateEventW
#define SetEvent modc_SetEvent
#include "http-winhttp-declarations.h"
#undef WinHttpOpen
#undef WinHttpConnect
#undef WinHttpOpenRequest
#undef WinHttpSetTimeouts
#undef WinHttpSetOption
#undef WinHttpAddRequestHeaders
#undef WinHttpSendRequest
#undef WinHttpReceiveResponse
#undef WinHttpQueryHeaders
#undef WinHttpReadData
#undef WinHttpCloseHandle
#undef WinHttpSetStatusCallback

#define MATCH(name) _Static_assert(__builtin_types_compatible_p(__typeof__(&name), __typeof__(&modc_##name)), #name)
MATCH(WinHttpOpen);
MATCH(WinHttpConnect);
MATCH(WinHttpOpenRequest);
MATCH(WinHttpSetTimeouts);
MATCH(WinHttpSetOption);
MATCH(WinHttpAddRequestHeaders);
MATCH(WinHttpSendRequest);
MATCH(WinHttpReceiveResponse);
MATCH(WinHttpQueryHeaders);
MATCH(WinHttpReadData);
MATCH(WinHttpCloseHandle);
MATCH(WinHttpSetStatusCallback);
#define MATCH_CONSTANT(actual, expected) _Static_assert((unsigned)(actual) == (unsigned)(expected), #actual)
MATCH_CONSTANT(WinHttpContextValue, WINHTTP_OPTION_CONTEXT_VALUE);
MATCH_CONSTANT(WinHttpMaxHeader, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE);
MATCH_CONSTANT(WinHttpDisableFeature, WINHTTP_OPTION_DISABLE_FEATURE);
MATCH_CONSTANT(WinHttpDisableAll, WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION);
MATCH_CONSTANT(WinHttpNoProxy, WINHTTP_ACCESS_TYPE_NO_PROXY);
MATCH_CONSTANT(WinHttpEscapeDisable, WINHTTP_FLAG_ESCAPE_DISABLE);
MATCH_CONSTANT(WinHttpEscapeDisableQuery, WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);
MATCH_CONSTANT(WinHttpSecure, WINHTTP_FLAG_SECURE);
MATCH_CONSTANT(WinHttpRawHeaders, WINHTTP_QUERY_RAW_HEADERS_CRLF);
MATCH_CONSTANT(WinHttpStatusCode, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER);
MATCH_CONSTANT(WinHttpAddHeader, WINHTTP_ADDREQ_FLAG_ADD);
MATCH_CONSTANT(WinHttpBadBuffer, ERROR_INSUFFICIENT_BUFFER);
MATCH_CONSTANT(WinHttpUtf8, CP_UTF8);
MATCH_CONSTANT(WinHttpUtf8Strict, MB_ERR_INVALID_CHARS);
MATCH_CONSTANT(WinHttpUtf16Strict, WC_ERR_INVALID_CHARS);
MATCH_CONSTANT(WinHttpHandleClosing, WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING);
MATCH_CONSTANT(WinHttpHandleNotifications, WINHTTP_CALLBACK_FLAG_HANDLES);
