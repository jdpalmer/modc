/* Computed #include: expand macros on the include line before parsing. */
#define PP_INC_HDR "pp_inc.h"
#include PP_INC_HDR

int main() {
	return PP_ANSWER == 42 ? 0 : 1;
}
