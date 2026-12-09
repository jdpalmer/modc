/* Out-of-range #if shifts must not be host UB; count >= 64 yields 0. */
#if (1 << 64) == 0
#define SHIFT64_OK 1
#else
#define SHIFT64_OK 0
#endif

#if (1 << -1) == 0
#define SHIFTNEG_OK 1
#else
#define SHIFTNEG_OK 0
#endif

#if (8 >> 64) == 0
#define SHR64_OK 1
#else
#define SHR64_OK 0
#endif

int main() {
	return (SHIFT64_OK && SHIFTNEG_OK && SHR64_OK) ? 0 : 1;
}
