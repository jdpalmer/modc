// fail: F:foreign functions cannot take ranged or tuple types

extern int foreign_fn(const char[..] text);
