// fail: F:extra tokens after #endif

#if 1
#endif unexpected_ident
int main() { return 0; }
