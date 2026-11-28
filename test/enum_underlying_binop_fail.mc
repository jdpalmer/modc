// fail: F:operator '|' is not allowed on an enum; cast explicitly

/* Tagged enums with underlying types stay distinct — no free bitwise. */
enum Mod : unsigned int {
	ModCTL = 0x100,
	ModSHIFT = 0x200
};

unsigned int mix() {
	return ModCTL | ModSHIFT;
}
