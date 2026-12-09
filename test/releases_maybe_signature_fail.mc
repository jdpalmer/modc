// fail: F:conflicting foreign declaration

extern void dispose([[releases?]] char* p);
extern void dispose([[releases]] char* p);
