// fail: F:implicit conversion from pointer to pointer requires a cast

struct Transform {
	int x;
};

struct Named {
	int id;
	Transform t;
};

int take([[borrows]] Transform* t) {
	return t.x;
}

int bad() {
	Named n = { 0 };
	n.id = 1;
	n.t.x = 2;
	return take(&n);
}
