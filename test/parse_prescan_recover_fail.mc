// fail: F:expected ';'
// fail: F:expected ';'
/* A sticky error_count must not skip_to_balance the next type decl. */
struct Bad1 { int x  };
struct Bad2 { int y  };
int main() {
	return 0;
}
