// fail: F:invalid c_libs name
#pragma modc c_libs(":libfoo.so.4,-lbar")
int main() {
	return 0;
}
