// fail: F:unterminated function-like macro invocation

#define f(a) a
int main() { return f(1; }
