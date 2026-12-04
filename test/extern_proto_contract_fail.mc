// fail: F:conflicting foreign declaration

extern void foreign_keep(int* value);
extern void foreign_keep([[retains]] int* value);
