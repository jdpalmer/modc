/* term package smoke (no live TTY required for config/API linkage). */
#include <assert.h>
#include <string.h>

#include <term>
#include <str>

int test_config_and_keys() {
	TermConfig cfg = { 0 };
	cstr_write(cfg.prog, "termtest");
	cfg.require_kitty = false;
	cfg.mouse = false;
	cfg.allow_non_tty = true;
	cfg.reserve_bottom = 1;
	/* Linkage + key constants are uint32_t constants. */
	assert(TermKeyUp != 0);
	assert(TermCTL != 0);
	assert((TermCTL | TermKeyUp) == (TermCTL | TermKeyUp));
	/* term_open(cfg) overload; allow_non_tty so CI without a TTY can open. */
	assert(term_open(cfg));
	term_close();
	return 0;
}

int main() {
	assert(test_config_and_keys() == 0);
	return 0;
}
