// fail: F:too few arguments provided to function-like macro invocation

#define ADD(a, b) ((a) + (b))
int main() { return ADD(1); }
