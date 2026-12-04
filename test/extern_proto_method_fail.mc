// fail: F:function prototypes are not allowed

struct Thing {
	int value;
};

extern int (Thing* t).foreign_fn();
