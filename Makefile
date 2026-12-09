# %C / modc — hosted C99 compiler (QBE backend)
#
# stdio/stdlib only. No lib9, no yacc.

CC ?= cc
# -Wno-format-truncation: intentional snprintf into HOST_PATH_MAX path buffers
# (GCC 7+ under -Wall; Clang/macOS does not warn).
CFLAGS ?= -O2 -g -Wall -Wno-unused -Wno-format-truncation
ROOT := $(abspath .)
.PHONY: all clean check check-special check-http-tls check-http-abi install uninstall format format-check asan ubsan
WINHTTP_CC ?= x86_64-w64-mingw32-gcc

PREFIX  ?= /usr/local
DESTDIR ?=
BINDIR  := $(PREFIX)/bin
MODCLIB := $(PREFIX)/lib/modc
HOST := $(ROOT)/src/host/include
BUILD := $(ROOT)/build
MODC := $(ROOT)/modc

# CalVer from root VERSION (YY.MM.R). Bump that file only for install/tag/release.
MODC_VERSION := $(shell tr -d '[:space:]' < $(ROOT)/VERSION)

# Keep Makefile.msvc OBJS basenames in sync when editing this list.
SRCS := src/main.c src/cli_build.c src/cli_cmd.c src/cli_selftest.c src/diag.c src/langdoc.c src/lex.c src/pp.c src/parse.c src/type.c src/format.c src/symbol.c src/check.c src/emit.c src/pkg.c src/fmt.c src/vendor.c src/host_os.c src/cache.c src/iface.c src/ini.c
OBJS := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS))

CFLAGS += -I$(BUILD) -DMODC_INCLUDE=\"$(HOST)\" -DMODC_PKG=\"$(ROOT)\"
ifdef ASAN
CFLAGS += -O1 -fsanitize=address -fno-omit-frame-pointer
endif
ifdef UBSAN
CFLAGS += -O1 -fsanitize=undefined
endif

# Do not export MODC_NO_SYSTEM_INCLUDES for `make check`: package tests such as
# net need host socket headers. `modc selftest` already defaults to hermetic stubs.

all: $(MODC)

# Rewrite user .mc sources (skips format golden inputs; skips files the lexer rejects).
format: $(MODC)
	@find . -name '*.mc' \
		! -name '.pkg.mc' ! -name '*.pkg.mc' \
		! -path './build/*' \
		! -path './test/format/messy.mc' \
		! -path './test/format/str_style.mc' \
		! -path './test/special/diag_tabs.mc' \
		! -path './test/pp_file_line_ok.mc' \
		! -path './test/pp_file_line_test.mc' \
		-print0 | while IFS= read -r -d '' f; do \
		./modc format "$$f" 2>/dev/null || true; \
	done

# Fail if any formattable .mc differs from modc format output.
# Read the file list from a temp file (not a pipe) so err=1 survives the loop.
format-check: $(MODC)
	@mkdir -p $(BUILD)
	@err=0; \
	find . -name '*.mc' \
		! -name '.pkg.mc' ! -name '*.pkg.mc' \
		! -path './build/*' \
		! -path './test/format/messy.mc' \
		! -path './test/format/str_style.mc' \
		! -path './test/special/diag_tabs.mc' \
		! -path './test/pp_file_line_ok.mc' \
		! -path './test/pp_file_line_test.mc' \
		>$(BUILD)/fmtchk.list; \
	while IFS= read -r f; do \
		cp "$$f" $(BUILD)/fmtchk.mc; \
		if ! ./modc format $(BUILD)/fmtchk.mc 2>/dev/null; then continue; fi; \
		if ! diff -q "$$f" $(BUILD)/fmtchk.mc >/dev/null; then \
			echo "not formatted: $$f"; err=1; \
		fi; \
	done <$(BUILD)/fmtchk.list; \
	exit $$err

$(BUILD)/version.h: $(ROOT)/VERSION
	@mkdir -p $(BUILD)
	@printf '%s\n' '#define MODC_VERSION "$(MODC_VERSION)"' > $@

$(MODC): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

$(BUILD)/%.o: src/%.c src/ast.h src/cli.h src/host_os.h $(BUILD)/version.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

# Build test/$(2) to $(BUILD)/$(1), require non-zero exit; $(3) is '|'-separated stderr needles (optional).
define expect_abort
	./modc build -o $(BUILD)/$(1) test/$(2)
	@$(BUILD)/$(1) >$(BUILD)/$(1).out 2>$(BUILD)/$(1).err; test $$? -ne 0
	@if [ -n '$(3)' ]; then \
		needles='$(3)'; IFS='|'; for n in $$needles; do \
			grep -q "$$n" $(BUILD)/$(1).err || exit 1; \
		done; \
	fi
endef

check: $(MODC)
	@mkdir -p $(BUILD)
	./modc test test
	./modc test test/special/cli_args_test.mc -- a b
	./modc test -M test test/testdriver
	./modc selftest
	# Conditional release contracts survive package interface serialization.
	@mkdir -p $(BUILD)/cache_maybe/lib $(BUILD)/cache_maybe/app
	@printf '%s\n' '#include <stdlib.h>' \
		'void maybe([[releases?]] char* p) { if (p != NULL) { free(p); } }' \
		'struct Item { int value; };' \
		'void ([[releases?]] Item* p).maybe_destroy() { free(p); }' \
		> $(BUILD)/cache_maybe/lib/mod.mc
	@printf '%s\n' '#include <lib>' 'int main() { return 0; }' \
		> $(BUILD)/cache_maybe/app/main.mc
	./modc build -M $(BUILD)/cache_maybe $(BUILD)/cache_maybe/app/main.mc \
		-o $(BUILD)/cache_maybe/out
	@grep -Fq '[[releases?]]' $(BUILD)/cache_maybe/lib/.pkg.mc
	@./modc doc -M $(BUILD)/cache_maybe lib | grep -Fq '[[releases?]]'
	@printf '%s\n' '#include <lib>' \
		'void bad([[releases?]] char* p) { maybe(p); *p = 1; }' \
		'void bad_method([[releases?]] Item* p) { p.maybe_destroy(); p.value = 1; }' \
		'int main() { return 0; }' > $(BUILD)/cache_maybe/app/main.mc
	@./modc build -M $(BUILD)/cache_maybe $(BUILD)/cache_maybe/app/main.mc \
		-o $(BUILD)/cache_maybe/bad 2>$(BUILD)/cache_maybe/bad.err; \
		test $$? -ne 0; \
		test "$$(grep -Fc "use of released value 'p'" $(BUILD)/cache_maybe/bad.err)" -eq 2
	# Earlier malformed declarations must not be hidden by later type errors.
	@./modc check test/decl_syntax_fail.mc >$(BUILD)/decl_syntax.out 2>&1; test $$? -ne 0
	@grep -q 'unexpected string literal in declaration' $(BUILD)/decl_syntax.out
	@! grep -q "unknown type 'Missing'" $(BUILD)/decl_syntax.out
	@./modc check test/decl_unknown_global_fail.mc >$(BUILD)/decl_unknown_global.out 2>&1; test $$? -ne 0
	@grep -q "unknown type 'Missing'" $(BUILD)/decl_unknown_global.out
	@! grep -q "unknown type 'Another'" $(BUILD)/decl_unknown_global.out
	# Carets must follow the lexer's expanded tab columns.
	@./modc check test/special/diag_tabs.mc >$(BUILD)/diag_tabs.out 2>&1; test $$? -ne 0
	@grep -Fx "$$(printf '  \t  ^')" $(BUILD)/diag_tabs.out >/dev/null
	@grep -Fx "$$(printf '  \t\t^')" $(BUILD)/diag_tabs.out >/dev/null
	@grep -Fx "$$(printf '  \t         ^')" $(BUILD)/diag_tabs.out >/dev/null

	# Driver must fail the process when typecheck prints errors (no pipeline masking).
	@./modc build -o $(BUILD)/dead_init_fail_bin test/dead_init_fail.mc \
		>$(BUILD)/dead_init_fail_build.out 2>$(BUILD)/dead_init_fail_build.err; \
		test $$? -ne 0
	@grep -q "initializer of 'x' is never used" $(BUILD)/dead_init_fail_build.err
	# check is API-only: body dead-init must not fail the process.
	@./modc check test/dead_init_fail.mc \
		>$(BUILD)/dead_init_fail_check.out 2>$(BUILD)/dead_init_fail_check.err; \
		test $$? -eq 0
	@! grep -q "initializer of" $(BUILD)/dead_init_fail_check.err
	@./modc build -M test -o $(BUILD)/extern_visibility test/extern_proto_visibility_fail.mc \
		>$(BUILD)/extern_visibility.out 2>&1; test $$? -ne 0
	@grep -q "undeclared identifier c_add_one" $(BUILD)/extern_visibility.out
	@./modc build -o $(BUILD)/extern_scope test/extern_scope \
		>$(BUILD)/extern_scope.out 2>&1; test $$? -ne 0
	@grep -q "undeclared identifier abs" $(BUILD)/extern_scope.out
	@./modc build -o $(BUILD)/extern_collision test/extern_collision \
		>$(BUILD)/extern_collision.out 2>&1; test $$? -ne 0
	@grep -q "conflicts with a foreign declaration" $(BUILD)/extern_collision.out
	@./modc build -M test -o $(BUILD)/extern_import_collision test/special/extern_import_collision.mc \
		>$(BUILD)/extern_import_collision.out 2>&1; test $$? -ne 0
	@grep -q "conflicts with a package function" $(BUILD)/extern_import_collision.out
	$(call expect_abort,bounds_oob,bounds_oob.mc,bounds: index|index == len|off-by-one)
	$(call expect_abort,bounds_param_oob,bounds_param_oob.mc,bounds: index)
	$(call expect_abort,bounds_subrange_oob,bounds_subrange_oob.mc,bounds: index)
	$(call expect_abort,bounds_subrange_order_oob,bounds_subrange_order_oob.mc,bounds: index)
	$(call expect_abort,null_recv_oob,null_recv_oob.mc,null method receiver)
	$(call expect_abort,size_overflow_oob,size_overflow_oob.mc,size: count)
	$(call expect_abort,div_zero_oob,div_zero_oob.mc,division by zero or overflow)
	$(call expect_abort,div_min_neg1_oob,div_min_neg1_oob.mc,division by zero or overflow)
	$(call expect_abort,overflow_add_oob,overflow_add_oob.mc,signed integer overflow)
	$(call expect_abort,overflow_mul_oob,overflow_mul_oob.mc,signed integer overflow)
	$(call expect_abort,overflow_neg_oob,overflow_neg_oob.mc,signed integer overflow)
	$(call expect_abort,copy_oob,copy_oob.mc,bounds: index)
	$(call expect_abort,shift_neg_lhs_oob,shift_neg_lhs_oob.mc,signed left shift overflow)
	$(call expect_abort,shift_ovf_oob,shift_ovf_oob.mc,signed left shift overflow)

	# --release omits traps (null recv should not print the checked message)
	./modc build --release -o $(BUILD)/null_recv_release test/null_recv_oob.mc
	@$(BUILD)/null_recv_release >$(BUILD)/null_recv_release.out 2>$(BUILD)/null_recv_release.err; test $$? -ne 0
	@! grep -q 'null method receiver' $(BUILD)/null_recv_release.err
	# --release: oversized alloc soft-fails (NULL) instead of size trap
	./modc build --release -o $(BUILD)/size_overflow_release test/size_overflow_oob.mc
	@$(BUILD)/size_overflow_release >$(BUILD)/size_overflow_release.out 2>$(BUILD)/size_overflow_release.err; test $$? -eq 0
	@! grep -q 'size: count' $(BUILD)/size_overflow_release.err
	# --release omits div traps (may SIGFPE / wrap; must not print div message)
	./modc build --release -o $(BUILD)/div_zero_release test/div_zero_oob.mc
	@$(BUILD)/div_zero_release >$(BUILD)/div_zero_release.out 2>$(BUILD)/div_zero_release.err; \
		! grep -q 'division by zero or overflow' $(BUILD)/div_zero_release.err
	# --release: signed overflow wraps (two's complement), no overflow message
	./modc build --release -o $(BUILD)/overflow_add_release test/overflow_add_oob.mc
	@$(BUILD)/overflow_add_release >$(BUILD)/overflow_add_release.out 2>$(BUILD)/overflow_add_release.err; \
		test $$? -eq 0
	@! grep -q 'signed integer overflow' $(BUILD)/overflow_add_release.err
	@grep -q 'wrapped' $(BUILD)/overflow_add_release.out
	./modc test --release test/special/wrap_test.mc
	# --release: copy soft-fails (false) instead of bounds trap
	./modc build --release -o $(BUILD)/copy_release test/copy_oob.mc
	@$(BUILD)/copy_release >$(BUILD)/copy_release.out 2>$(BUILD)/copy_release.err; test $$? -eq 0
	@! grep -q 'bounds: index' $(BUILD)/copy_release.err
	$(call expect_abort,crash_panic,crash_panic_die.mc,)
	$(call expect_abort,crash_cleanup,crash_cleanup_die.mc,cleaned|after-cleanup)
	$(call expect_abort,crash_signal,crash_signal_die.mc,cleaned|crash: SIGSEGV)

# Optional local TLS integration test; requires OpenSSL.
check-http-tls: $(MODC)
	sh test/special/http_tls.sh

# Optional ABI checks; require curl headers and a Win64 SDK cross-compiler.
check-http-abi:
	@mkdir -p $(BUILD)
	@sed -n '/^\/\/ BEGIN HTTP CURL ABI$$/,/^\/\/ END HTTP CURL ABI$$/{s/^static struct /struct /;p;}' http/unix.mc >$(BUILD)/http-curl-declarations.h
	@sed -n '/^\/\/ BEGIN HTTP CURL CONSTANTS$$/,/^\/\/ END HTTP CURL CONSTANTS$$/{s/^static enum/enum/;p;}' http/unix.mc >>$(BUILD)/http-curl-declarations.h
	@sed -n 's/^static size_t http_curl_body(\(.*\)) {$$/extern size_t http_curl_body(\1);/p' http/unix.mc >>$(BUILD)/http-curl-declarations.h
	@sed -n 's/^static size_t http_curl_header(\(.*\)) {$$/extern size_t http_curl_header(\1);/p' http/unix.mc >>$(BUILD)/http-curl-declarations.h
	@sed -n '/^\/\/ BEGIN HTTP WINHTTP ABI$$/,/^\/\/ END HTTP WINHTTP ABI$$/p' http/win32.mc >$(BUILD)/http-winhttp-declarations.h
	@sed -n '/^\/\/ BEGIN HTTP WINHTTP CONSTANTS$$/,/^\/\/ END HTTP WINHTTP CONSTANTS$$/{s/^static enum : unsigned/enum/;p;}' http/win32.mc >>$(BUILD)/http-winhttp-declarations.h
	$(CC) -std=c11 -Wall -Wextra -Werror -I$(BUILD) test/special/http_curl_abi.c -o $(BUILD)/http-curl-abi
	$(BUILD)/http-curl-abi
	$(WINHTTP_CC) -std=c11 -Wall -Wextra -Werror -I$(BUILD) -c test/special/http_winhttp_abi.c -o $(BUILD)/http-winhttp-abi.o

# Optional host integration (vendor, cache, format, doc, includes).
check-special: $(MODC)
	@mkdir -p $(BUILD)
	# --- vendor: happy path, version conflict, symlink refuse, shell inject ---
	@rm -rf $(BUILD)/vrepos $(BUILD)/vendor_app $(BUILD)/vendor_conflict $(BUILD)/vendor_atomic $(BUILD)/vendor_app-bin $(BUILD)/vendor_inject $(BUILD)/vendor-pwned $(BUILD)/vendor_rooted $(BUILD)/vendor_rooted-bin
	@mkdir -p $(BUILD)/vrepos/log $(BUILD)/vrepos/engine $(BUILD)/vrepos/ui $(BUILD)/vrepos/linkdep $(BUILD)/vrepos/rooted/src $(BUILD)/vendor_app $(BUILD)/vendor_conflict $(BUILD)/vendor_atomic/vendor/old $(BUILD)/vendor_inject $(BUILD)/vendor_rooted
	@cp test/vendor_fix/log/mod.mc test/vendor_fix/log/modc.ini $(BUILD)/vrepos/log/
	@cp test/vendor_fix/engine/mod.mc $(BUILD)/vrepos/engine/
	@cp test/vendor_fix/ui/mod.mc $(BUILD)/vrepos/ui/
	@cp test/vendor_fix/rooted/modc.ini test/vendor_fix/rooted/README.md $(BUILD)/vrepos/rooted/
	@cp test/vendor_fix/rooted/src/mod.mc $(BUILD)/vrepos/rooted/src/
	@cp test/vendor_fix/app/main.mc $(BUILD)/vendor_app/
	@cd $(BUILD)/vrepos/log && git init -q && git add . && git -c user.email=t@test.com -c user.name=t commit -q -m init && git tag v1
	@printf '[package]\nname = engine\n\n[deps.log]\ngit = file://$(BUILD)/vrepos/log\ntag = v1\n' > $(BUILD)/vrepos/engine/modc.ini
	@printf '[package]\nname = ui\n\n[deps.log]\ngit = file://$(BUILD)/vrepos/log\ntag = v1\n' > $(BUILD)/vrepos/ui/modc.ini
	@cd $(BUILD)/vrepos/engine && git init -q && git add . && git -c user.email=t@test.com -c user.name=t commit -q -m init && git tag v1
	@cd $(BUILD)/vrepos/ui && git init -q && git add . && git -c user.email=t@test.com -c user.name=t commit -q -m init && git tag v1
	@cd $(BUILD)/vrepos/rooted && git init -q && git add . && git -c user.email=t@test.com -c user.name=t commit -q -m init && git tag v1
	@cp test/vendor_fix/log/mod.mc $(BUILD)/vrepos/linkdep/
	@cd $(BUILD)/vrepos/linkdep && ln -s . loop && git init -q && git add . && git -c user.email=t@test.com -c user.name=t commit -q -m init && git tag v1
	@printf '[deps.engine]\ngit = file://$(BUILD)/vrepos/engine\ntag = v1\n\n[deps.ui]\ngit = file://$(BUILD)/vrepos/ui\ntag = v1\n' > $(BUILD)/vendor_app/modc.ini
	./modc vendor -C $(BUILD)/vendor_app
	./modc build $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin
	$(BUILD)/vendor_app-bin
	# [package] root=: materialize .mc tree only; package include works without consumer subdir.
	@printf '[deps.rooted]\ngit = file://$(BUILD)/vrepos/rooted\ntag = v1\n' > $(BUILD)/vendor_rooted/modc.ini
	@printf '%s\n' '#include <rooted>' 'int main() { return rooted_val() == 3 ? 0 : 1; }' \
		> $(BUILD)/vendor_rooted/main.mc
	./modc vendor -C $(BUILD)/vendor_rooted
	@test -f $(BUILD)/vendor_rooted/vendor/rooted/mod.mc
	@test ! -e $(BUILD)/vendor_rooted/vendor/rooted/src
	@test ! -e $(BUILD)/vendor_rooted/vendor/rooted/README.md
	./modc build $(BUILD)/vendor_rooted/main.mc -o $(BUILD)/vendor_rooted-bin
	$(BUILD)/vendor_rooted-bin
	# Untouched vendor freeze still hits; hand-edits bust content stamp + --check.
	./modc build -v $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin \
		2>&1 | tee $(BUILD)/vendor_freeze.log
	@grep -q 'cache hit pkg engine' $(BUILD)/vendor_freeze.log
	@grep -q 'cache hit graph' $(BUILD)/vendor_freeze.log
	./modc vendor --check -C $(BUILD)/vendor_app
	@printf '%s\n' '#include <log>' 'int engine_val() { log_ping(); return 7; } /* touch */' \
		> $(BUILD)/vendor_app/vendor/engine/mod.mc
	@./modc vendor --check -C $(BUILD)/vendor_app >$(BUILD)/vendor_check_edit.out 2>&1; test $$? -ne 0
	@grep -Fq 'vendor/engine is stale' $(BUILD)/vendor_check_edit.out
	./modc build -v $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin \
		2>&1 | tee $(BUILD)/vendor_freeze_edit.log
	@grep -q 'cache miss pkg engine' $(BUILD)/vendor_freeze_edit.log
	$(BUILD)/vendor_app-bin
	# A lock edit drops the freeze stamp; untouched sources rehash to the same impl and hit.
	./modc vendor -C $(BUILD)/vendor_app
	./modc build $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin
	@printf '\n# freeze-bust\n' >> $(BUILD)/vendor_app/modc.lock
	./modc build -v $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin \
		2>&1 | tee $(BUILD)/vendor_freeze2.log
	@grep -q 'cache hit pkg engine' $(BUILD)/vendor_freeze2.log
	$(BUILD)/vendor_app-bin
	# Missing .modc-vendor-rev refuses freeze (source edit misses).
	./modc vendor -C $(BUILD)/vendor_app
	./modc build $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin
	@rm -f $(BUILD)/vendor_app/vendor/engine/.modc-vendor-rev
	@printf '%s\n' '#include <log>' 'int engine_val() { log_ping(); return 7; } /* rev */' \
		> $(BUILD)/vendor_app/vendor/engine/mod.mc
	./modc build -v $(BUILD)/vendor_app/main.mc -o $(BUILD)/vendor_app-bin \
		2>&1 | tee $(BUILD)/vendor_freeze_rev.log
	@grep -q 'cache miss pkg engine' $(BUILD)/vendor_freeze_rev.log
	$(BUILD)/vendor_app-bin
	@printf '\n/* v2 */\n' >> $(BUILD)/vrepos/log/mod.mc
	@cd $(BUILD)/vrepos/log && git add mod.mc && git -c user.email=t@test.com -c user.name=t commit -q -m v2 && git tag v2
	@printf '[package]\nname = ui\n\n[deps.log]\ngit = file://$(BUILD)/vrepos/log\ntag = v2\n' > $(BUILD)/vrepos/ui/modc.ini
	@cd $(BUILD)/vrepos/ui && git add modc.ini && git -c user.email=t@test.com -c user.name=t commit -q -m v2 && git tag v2
	@printf '[deps.engine]\ngit = file://$(BUILD)/vrepos/engine\ntag = v1\n\n[deps.ui]\ngit = file://$(BUILD)/vrepos/ui\ntag = v2\n' > $(BUILD)/vendor_conflict/modc.ini
	@./modc vendor -C $(BUILD)/vendor_conflict >$(BUILD)/vendor_conflict.out 2>&1; test $$? -ne 0
	@grep -Fq 'version conflict for "log"' $(BUILD)/vendor_conflict.out
	@printf '[deps.linkdep]\ngit = file://$(BUILD)/vrepos/linkdep\ntag = v1\n' > $(BUILD)/vendor_atomic/modc.ini
	@./modc vendor -C $(BUILD)/vendor_atomic >$(BUILD)/vendor_atomic.out 2>&1; test $$? -ne 0
	@grep -Fq 'refusing to follow symlink' $(BUILD)/vendor_atomic.out
	@printf '[deps.bad]\ngit = $$(touch $(BUILD)/vendor-pwned)\nrev = 0000000000000000000000000000000000000000\n' > $(BUILD)/vendor_inject/modc.ini
	@./modc vendor -C $(BUILD)/vendor_inject >/dev/null 2>&1; test $$? -ne 0
	@test ! -e $(BUILD)/vendor-pwned
	@printf '[deps.bad]\ngit = --upload-pack=evil\nrev = 0000000000000000000000000000000000000000\n' > $(BUILD)/vendor_inject/modc.ini
	@./modc vendor -C $(BUILD)/vendor_inject >$(BUILD)/vendor_inject.out 2>&1; test $$? -ne 0
	@grep -Fq 'git URL' $(BUILD)/vendor_inject.out
	@printf '[deps.bad]\ngit = file://$(BUILD)/vrepos/log\nrev = --output=/tmp/modc-vendor-pwned\n' > $(BUILD)/vendor_inject/modc.ini
	@./modc vendor -C $(BUILD)/vendor_inject >$(BUILD)/vendor_inject.out 2>&1; test $$? -ne 0
	@grep -Fq 'invalid rev' $(BUILD)/vendor_inject.out
	@test ! -e /tmp/modc-vendor-pwned
	# --- cache: miss, hit, one foreign invalidation ---
	./modc clean test/cli_build_test.mc >/dev/null
	./modc build -v test/cli_build_test.mc -o $(BUILD)/cache_cli 2>&1 | tee $(BUILD)/cache_cli1.log
	@grep -q 'cache miss graph' $(BUILD)/cache_cli1.log
	./modc build -v test/cli_build_test.mc -o $(BUILD)/cache_cli 2>&1 | tee $(BUILD)/cache_cli2.log
	@grep -q 'cache hit graph' $(BUILD)/cache_cli2.log
	$(BUILD)/cache_cli
	./modc clean test/pkg_csrc_test.mc >/dev/null
	./modc build -v test/pkg_csrc_test.mc -o $(BUILD)/cache_csrc 2>&1 | tee $(BUILD)/cache_csrc1.log
	@grep -q 'cache miss foreign' $(BUILD)/cache_csrc1.log
	@printf '%s\n' 'int c_add_one(int x); /* cache invalidation */' > test/pkg_csrc/shim/add_one.h
	./modc build -v test/pkg_csrc_test.mc -o $(BUILD)/cache_csrc 2>&1 | tee $(BUILD)/cache_csrc2.log
	@grep -q 'cache miss foreign' $(BUILD)/cache_csrc2.log
	@printf '%s\n' 'int c_add_one(int x);' > test/pkg_csrc/shim/add_one.h
	$(BUILD)/cache_csrc
	# --- cache: partial rebuild must not clobber hit-pkg .pkg.meta / .pkg.o ---
	@rm -rf $(BUILD)/cache_stale
	@mkdir -p $(BUILD)/cache_stale/roots/pkg_a $(BUILD)/cache_stale/roots/pkg_b \
		$(BUILD)/cache_stale/roots/pkg_lib $(BUILD)/cache_stale/roots/pkg_other \
		$(BUILD)/cache_stale/deps_app $(BUILD)/cache_stale/link_app
	@printf '%s\n' 'enum { SECRET = 7 };' > $(BUILD)/cache_stale/roots/pkg_a/secret.h
	@printf '%s\n' '#include "secret.h"' 'int a_val() { return SECRET; }' \
		> $(BUILD)/cache_stale/roots/pkg_a/mod.mc
	@printf '%s\n' 'int b_val() { return 1; }' > $(BUILD)/cache_stale/roots/pkg_b/mod.mc
	@printf '%s\n' '#include <pkg_a>' '#include <pkg_b>' \
		'int main() { return a_val() + b_val() == 8 ? 0 : 1; }' \
		> $(BUILD)/cache_stale/deps_app/main.mc
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/deps_app/main.mc \
		-o $(BUILD)/cache_stale/deps_out
	@cp $(BUILD)/cache_stale/roots/pkg_a/.pkg.meta $(BUILD)/cache_stale/pkg_a.meta.bak
	@cp $(BUILD)/cache_stale/roots/pkg_a/.pkg.o $(BUILD)/cache_stale/pkg_a.o.bak
	@printf '%s\n' 'int b_val() { return 1; } /* touch */' \
		> $(BUILD)/cache_stale/roots/pkg_b/mod.mc
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/deps_app/main.mc \
		-o $(BUILD)/cache_stale/deps_out -v 2>&1 | tee $(BUILD)/cache_stale/deps_partial.log
	@grep -q 'cache hit pkg pkg_a' $(BUILD)/cache_stale/deps_partial.log
	@cmp -s $(BUILD)/cache_stale/roots/pkg_a/.pkg.meta $(BUILD)/cache_stale/pkg_a.meta.bak
	@cmp -s $(BUILD)/cache_stale/roots/pkg_a/.pkg.o $(BUILD)/cache_stale/pkg_a.o.bak
	@printf '%s\n' 'enum { SECRET = 99 };' > $(BUILD)/cache_stale/roots/pkg_a/secret.h
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/deps_app/main.mc \
		-o $(BUILD)/cache_stale/deps_out -v 2>&1 | tee $(BUILD)/cache_stale/deps_hdr.log
	@grep -q 'cache miss pkg pkg_a' $(BUILD)/cache_stale/deps_hdr.log
	# External -I headers must invalidate package hits via .pkg.deps.
	@mkdir -p $(BUILD)/cache_stale/extinc $(BUILD)/cache_stale/ext_app $(BUILD)/cache_stale/roots/pkg_ext
	@printf '%s\n' 'enum { EXT_SECRET = 11 };' > $(BUILD)/cache_stale/extinc/ext.h
	@printf '%s\n' '#include "ext.h"' 'int ext_val() { return EXT_SECRET; }' \
		> $(BUILD)/cache_stale/roots/pkg_ext/mod.mc
	@printf '%s\n' '#include <pkg_ext>' 'int main() { return ext_val() == 11 ? 0 : 1; }' \
		> $(BUILD)/cache_stale/ext_app/main.mc
	./modc build -M $(BUILD)/cache_stale/roots -I $(BUILD)/cache_stale/extinc \
		$(BUILD)/cache_stale/ext_app/main.mc -o $(BUILD)/cache_stale/ext_out
	$(BUILD)/cache_stale/ext_out
	@printf '%s\n' 'enum { EXT_SECRET = 12 };' > $(BUILD)/cache_stale/extinc/ext.h
	./modc build -M $(BUILD)/cache_stale/roots -I $(BUILD)/cache_stale/extinc \
		$(BUILD)/cache_stale/ext_app/main.mc -o $(BUILD)/cache_stale/ext_out -v \
		>$(BUILD)/cache_stale/ext_hdr.log 2>&1
	@grep -q 'cache miss pkg pkg_ext' $(BUILD)/cache_stale/ext_hdr.log
	$(BUILD)/cache_stale/ext_out; test $$? -ne 0
	@printf '%s\n' '#include <pkg_ext>' 'int main() { return ext_val() == 12 ? 0 : 1; }' \
		> $(BUILD)/cache_stale/ext_app/main.mc
	./modc build -M $(BUILD)/cache_stale/roots -I $(BUILD)/cache_stale/extinc \
		$(BUILD)/cache_stale/ext_app/main.mc -o $(BUILD)/cache_stale/ext_out
	$(BUILD)/cache_stale/ext_out
	# Headers a c_sources file includes from outside the package must invalidate it too.
	@mkdir -p $(BUILD)/cache_stale/cext_app $(BUILD)/cache_stale/roots/pkg_cext
	@printf '%s\n' '#define C_SECRET 21' > $(BUILD)/cache_stale/extinc/cext.h
	@printf '%s\n' '#include "cext.h"' 'int c_secret(void) { return C_SECRET; }' \
		> $(BUILD)/cache_stale/roots/pkg_cext/shim.c
	@printf '%s\n' 'int c_secret(void);' > $(BUILD)/cache_stale/roots/pkg_cext/shim.h
	@printf '%s\n' '#pragma modc c_sources("shim.c")' '#include "shim.h"' \
		'int cext_val() { return c_secret(); }' > $(BUILD)/cache_stale/roots/pkg_cext/mod.mc
	@printf '%s\n' '#include <pkg_cext>' 'int main() { return cext_val() == 22 ? 0 : 1; }' \
		> $(BUILD)/cache_stale/cext_app/main.mc
	./modc build -M $(BUILD)/cache_stale/roots -I $(BUILD)/cache_stale/extinc \
		$(BUILD)/cache_stale/cext_app/main.mc -o $(BUILD)/cache_stale/cext_out
	$(BUILD)/cache_stale/cext_out; test $$? -ne 0
	@printf '%s\n' '#define C_SECRET 22' > $(BUILD)/cache_stale/extinc/cext.h
	./modc build -M $(BUILD)/cache_stale/roots -I $(BUILD)/cache_stale/extinc \
		$(BUILD)/cache_stale/cext_app/main.mc -o $(BUILD)/cache_stale/cext_out
	$(BUILD)/cache_stale/cext_out
	@printf '%s\n' '#pragma modc c_libs(m)' 'double lib_add(double x) { return x + 1.0; }' \
		> $(BUILD)/cache_stale/roots/pkg_lib/mod.mc
	@printf '%s\n' 'int other_val() { return 1; }' \
		> $(BUILD)/cache_stale/roots/pkg_other/mod.mc
	@printf '%s\n' '#include <pkg_lib>' '#include <pkg_other>' \
		'int main() { return (lib_add(1.0) == 2.0 && other_val() == 1) ? 0 : 1; }' \
		> $(BUILD)/cache_stale/link_app/main.mc
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		-o $(BUILD)/cache_stale/link_out
	@cp $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta $(BUILD)/cache_stale/pkg_lib.meta.bak
	@printf '%s\n' 'int other_val() { return 1; } /* touch */' \
		> $(BUILD)/cache_stale/roots/pkg_other/mod.mc
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		-o $(BUILD)/cache_stale/link_out -v 2>&1 | tee $(BUILD)/cache_stale/link_partial.log
	@grep -q 'cache hit pkg pkg_lib' $(BUILD)/cache_stale/link_partial.log
	@grep -q -- '-l m' $(BUILD)/cache_stale/link_partial.log
	@cmp -s $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta $(BUILD)/cache_stale/pkg_lib.meta.bak
	@grep -Fq 'libs = m' $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta
	@! grep -Eq '^libs = .*m' $(BUILD)/cache_stale/roots/pkg_other/.pkg.meta
	@! grep -Eq '^libs = .*m' crash/.pkg.meta
	$(BUILD)/cache_stale/link_out
	# Changed linker argv must force a relink even when packages are hits.
	@cp -p $(BUILD)/cache_stale/link_out $(BUILD)/cache_stale/link_out.bak
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		-o $(BUILD)/cache_stale/link_out -v >$(BUILD)/cache_stale/link_uptodate.log 2>&1
	@! grep -q '^\+ cc ' $(BUILD)/cache_stale/link_uptodate.log
	@cmp -s $(BUILD)/cache_stale/link_out $(BUILD)/cache_stale/link_out.bak
	@./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		-o $(BUILD)/cache_stale/link_out -v -- -l:libmodc_missing_linkargv.so.4 \
		>$(BUILD)/cache_stale/link_argv.log 2>&1; test $$? -ne 0
	@grep -Fq -- '-l:libmodc_missing_linkargv.so.4' $(BUILD)/cache_stale/link_argv.log
	# Duplicate declarations must remain attributed to both packages.
	@printf '%s\n' '#pragma modc c_libs(m)' 'int other_val() { return 1; }' \
		> $(BUILD)/cache_stale/roots/pkg_other/mod.mc
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		-o $(BUILD)/cache_stale/link_out
	@grep -Fxq 'libs = m' $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta
	@grep -Fxq 'libs = m' $(BUILD)/cache_stale/roots/pkg_other/.pkg.meta
	@printf '%s\n' '#pragma modc c_libs(m)' '#pragma modc frameworks(Foundation)' \
		'double lib_add(double x) { return x + 1.0; }' > $(BUILD)/cache_stale/roots/pkg_lib/mod.mc
	@printf '%s\n' '#pragma modc c_libs(m)' '#pragma modc frameworks(Foundation)' \
		'int other_val() { return 1; }' > $(BUILD)/cache_stale/roots/pkg_other/mod.mc
	./modc build --prebuild -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc
	@grep -Fxq 'frameworks = Foundation' $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta
	@grep -Fxq 'frameworks = Foundation' $(BUILD)/cache_stale/roots/pkg_other/.pkg.meta
	@! grep -Eq '^frameworks = .*Foundation' crash/.pkg.meta
	@sed 's/^version = 2$$/version = 1/' $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta \
		> $(BUILD)/cache_stale/old.meta
	@mv $(BUILD)/cache_stale/old.meta $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta
	./modc build --prebuild -v -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/link_app/main.mc \
		>$(BUILD)/cache_stale/old-version.log 2>&1
	@grep -q 'cache miss pkg pkg_lib' $(BUILD)/cache_stale/old-version.log
	@grep -Fxq 'version = 2' $(BUILD)/cache_stale/roots/pkg_lib/.pkg.meta
	# HTTP's link requirements must not leak into crash or a later plain build.
	./modc build --prebuild test/http_api_test.mc
	@! grep -Ei '^libs = .*curl' crash/.pkg.meta
	@printf '%s\n' 'enum { SECRET = 7 };' > $(BUILD)/cache_stale/roots/pkg_a/secret.h
	./modc build -M $(BUILD)/cache_stale/roots $(BUILD)/cache_stale/deps_app/main.mc \
		-o $(BUILD)/cache_stale/plain_out -v >$(BUILD)/cache_stale/plain.log 2>&1
	@! grep -Ei 'curl' $(BUILD)/cache_stale/plain.log
	$(BUILD)/cache_stale/plain_out
	# Prebuild succeeds without the requested library, for both misses and hits.
	@mkdir -p $(BUILD)/cache_stale/prebuild
	@printf '%s\n' '#pragma modc c_libs(":libmodc_missing_prebuild_test.so.4")' \
		'int main() { return 0; }' >$(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc
	./modc build --prebuild $(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc
	@grep -Fq 'libs = :libmodc_missing_prebuild_test.so.4' $(BUILD)/cache_stale/prebuild/.pkg.meta
	@test -f $(BUILD)/cache_stale/prebuild/.pkg.o
	@test -f $(BUILD)/cache_stale/prebuild/.pkg.mc
	@test ! -f $(BUILD)/soname_prebuild_probe
	./modc build --prebuild -v $(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc >$(BUILD)/cache_stale/prebuild.log 2>&1
	@grep -q 'cache hit graph' $(BUILD)/cache_stale/prebuild.log
	@./modc build $(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc -o $(BUILD)/cache_stale/prebuild-out -v \
		>$(BUILD)/cache_stale/prebuild-link.log 2>&1; test $$? -ne 0
	@grep -Fq -- '-l:libmodc_missing_prebuild_test.so.4' $(BUILD)/cache_stale/prebuild-link.log
	@./modc build --prebuild $(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc -o $(BUILD)/cache_stale/prebuild-out \
		>$(BUILD)/cache_stale/prebuild-bad.log 2>&1; test $$? -ne 0
	@grep -q 'cannot be combined' $(BUILD)/cache_stale/prebuild-bad.log
	@./modc build --prebuild $(BUILD)/cache_stale/prebuild/soname_prebuild_probe.mc -- -lm \
		>$(BUILD)/cache_stale/prebuild-bad.log 2>&1; test $$? -ne 0
	@grep -q 'cannot be combined' $(BUILD)/cache_stale/prebuild-bad.log
	# Exercise exact ELF linking without an unversioned .so symlink on Linux.
	@if [ "`uname -s`" = Linux ]; then \
		mkdir -p $(BUILD)/cache_stale/soname/app $(BUILD)/cache_stale/soname/lib; \
		printf '%s\n' 'int soname_probe(void) { return 42; }' >$(BUILD)/cache_stale/soname/probe.c; \
		cc -fPIC -shared -Wl,-soname,libmodc_soname_probe.so.4 \
			-o $(BUILD)/cache_stale/soname/lib/libmodc_soname_probe.so.4 $(BUILD)/cache_stale/soname/probe.c || exit 1; \
		printf '%s\n' '#pragma modc c_libs(":libmodc_soname_probe.so.4")' \
			'extern int soname_probe();' 'int main() { return soname_probe() == 42 ? 0 : 1; }' \
			>$(BUILD)/cache_stale/soname/app/main.mc; \
		for cc in gcc clang; do \
			if command -v $$cc >/dev/null 2>&1; then \
				MODC_CC=$$cc ./modc build $(BUILD)/cache_stale/soname/app/main.mc \
					-o $(BUILD)/cache_stale/soname/app-$$cc -- -L$(BUILD)/cache_stale/soname/lib || exit 1; \
				LD_LIBRARY_PATH=$(BUILD)/cache_stale/soname/lib $(BUILD)/cache_stale/soname/app-$$cc || exit 1; \
			fi; \
		done; \
	fi
	# Installation prebuilds the stdlib without invoking an executable link.
	@mkdir -p $(BUILD)/cache_stale/install-probe
	@printf '%s\n' '#!/bin/sh' 'for arg in "$$@"; do' \
		'  if [ "$$arg" = "-c" ]; then exec cc "$$@"; fi' \
		'done' 'echo unexpected executable link >&2' 'exit 1' \
		>$(BUILD)/cache_stale/install-probe/cc
	@chmod +x $(BUILD)/cache_stale/install-probe/cc
	@MODC_CC=$(BUILD)/cache_stale/install-probe/cc $(MAKE) install \
		DESTDIR=$(BUILD)/cache_stale/install-probe/stage PREFIX=/usr/local \
		>$(BUILD)/cache_stale/install-probe/install.log 2>&1 || \
		{ cat $(BUILD)/cache_stale/install-probe/install.log; exit 1; }
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/net/.pkg.o
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/net/.pkg.meta
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/http/.pkg.o
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/http/.pkg.meta
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/json/.pkg.o
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/json/.pkg.meta
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/url/.pkg.o
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/url/.pkg.meta
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/rand/.pkg.o
	@test -f $(BUILD)/cache_stale/install-probe/stage/usr/local/lib/modc/pkg/rand/.pkg.meta
	# --- cache: body-only dep edit keeps importer hit; API change misses ---
	@rm -rf $(BUILD)/cache_iface
	@mkdir -p $(BUILD)/cache_iface/roots/lib $(BUILD)/cache_iface/app
	@printf '%s\n' 'static int secret() { return 7; }' \
		'int lib_val() { return secret(); }' \
		> $(BUILD)/cache_iface/roots/lib/mod.mc
	@printf '%s\n' '#include <lib>' \
		'int main() { return lib_val() == 7 ? 0 : 1; }' \
		> $(BUILD)/cache_iface/app/main.mc
	./modc build -M $(BUILD)/cache_iface/roots $(BUILD)/cache_iface/app/main.mc \
		-o $(BUILD)/cache_iface/out
	$(BUILD)/cache_iface/out
	@printf '%s\n' 'static int secret() { return 7; } /* body */' \
		'int lib_val() { return secret(); }' \
		> $(BUILD)/cache_iface/roots/lib/mod.mc
	./modc build -M $(BUILD)/cache_iface/roots $(BUILD)/cache_iface/app/main.mc \
		-o $(BUILD)/cache_iface/out -v 2>&1 | tee $(BUILD)/cache_iface/body.log
	@grep -q 'cache miss pkg lib' $(BUILD)/cache_iface/body.log
	@grep -q 'cache hit pkg app' $(BUILD)/cache_iface/body.log
	$(BUILD)/cache_iface/out
	@printf '%s\n' 'static int secret() { return 7; }' \
		'int lib_val() { return secret(); }' \
		'int lib_extra() { return 1; }' \
		> $(BUILD)/cache_iface/roots/lib/mod.mc
	./modc build -M $(BUILD)/cache_iface/roots $(BUILD)/cache_iface/app/main.mc \
		-o $(BUILD)/cache_iface/out -v 2>&1 | tee $(BUILD)/cache_iface/api.log
	@grep -q 'cache miss pkg lib' $(BUILD)/cache_iface/api.log
	@grep -q 'cache miss pkg app' $(BUILD)/cache_iface/api.log
	$(BUILD)/cache_iface/out
	# --- cache: modc check reuses exports; body-only keeps importer hit ---
	./modc check -M $(BUILD)/cache_iface/roots $(BUILD)/cache_iface/app/main.mc \
		-v 2>&1 | tee $(BUILD)/cache_iface/check_hit.log
	@grep -q 'cache hit graph' $(BUILD)/cache_iface/check_hit.log
	@printf '%s\n' 'static int secret() { return 7; } /* check-body */' \
		'int lib_val() { return secret(); }' \
		'int lib_extra() { return 1; }' \
		> $(BUILD)/cache_iface/roots/lib/mod.mc
	./modc check -M $(BUILD)/cache_iface/roots $(BUILD)/cache_iface/app/main.mc \
		-v 2>&1 | tee $(BUILD)/cache_iface/check_body.log
	@grep -q 'cache miss pkg lib' $(BUILD)/cache_iface/check_body.log
	@grep -q 'cache hit pkg app' $(BUILD)/cache_iface/check_body.log
	# --- check is parse_only: body type errors ignored; build catches them ---
	@rm -rf $(BUILD)/check_parse_only
	@mkdir -p $(BUILD)/check_parse_only
	@printf '%s\n' 'int main() { return "nope"; }' \
		> $(BUILD)/check_parse_only/main.mc
	./modc check $(BUILD)/check_parse_only/main.mc
	@./modc build $(BUILD)/check_parse_only/main.mc \
		-o $(BUILD)/check_parse_only/out >/dev/null 2>&1; test $$? -ne 0
	# --- cache: same basename packages get distinct ids (no shared meta) ---
	@rm -rf $(BUILD)/cache_pkgid
	@mkdir -p $(BUILD)/cache_pkgid/left/util $(BUILD)/cache_pkgid/right/util \
		$(BUILD)/cache_pkgid/app
	@printf '%s\n' 'int left_util() { return 1; }' \
		> $(BUILD)/cache_pkgid/left/util/mod.mc
	@printf '%s\n' 'int right_util() { return 2; }' \
		> $(BUILD)/cache_pkgid/right/util/mod.mc
	@printf '%s\n' '#include <left/util>' '#include <right/util>' \
		'int main() { return left_util() + right_util() == 3 ? 0 : 1; }' \
		> $(BUILD)/cache_pkgid/app/main.mc
	./modc build -M $(BUILD)/cache_pkgid $(BUILD)/cache_pkgid/app/main.mc \
		-o $(BUILD)/cache_pkgid/out
	$(BUILD)/cache_pkgid/out
	@test -f $(BUILD)/cache_pkgid/left/util/.pkg.meta
	@test -f $(BUILD)/cache_pkgid/right/util/.pkg.meta
	@! cmp -s $(BUILD)/cache_pkgid/left/util/.pkg.meta $(BUILD)/cache_pkgid/right/util/.pkg.meta
	@printf '%s\n' 'int left_util() { return 1; } /* touch */' \
		> $(BUILD)/cache_pkgid/left/util/mod.mc
	./modc build -M $(BUILD)/cache_pkgid $(BUILD)/cache_pkgid/app/main.mc \
		-o $(BUILD)/cache_pkgid/out -v 2>&1 | tee $(BUILD)/cache_pkgid/touch.log
	@grep -q 'cache miss pkg util-' $(BUILD)/cache_pkgid/touch.log
	@grep -q 'cache hit pkg util-' $(BUILD)/cache_pkgid/touch.log
	$(BUILD)/cache_pkgid/out
	# --- cache: .pkg.mc bytes are path-stable (same API → identical iface) ---
	@rm -rf $(BUILD)/cache_expstab $(BUILD)/cache_expstab2
	@mkdir -p $(BUILD)/cache_expstab/lib $(BUILD)/cache_expstab/app
	@printf '%s\n' 'int add(int a, int b) { return a + b; }' \
		> $(BUILD)/cache_expstab/lib/mod.mc
	@printf '%s\n' '#include <lib>' 'int main() { return add(1, 2) == 3 ? 0 : 1; }' \
		> $(BUILD)/cache_expstab/app/main.mc
	./modc build -M $(BUILD)/cache_expstab $(BUILD)/cache_expstab/app/main.mc \
		-o $(BUILD)/cache_expstab/out
	@mkdir -p $(BUILD)/cache_expstab2/lib $(BUILD)/cache_expstab2/app
	@cp $(BUILD)/cache_expstab/lib/mod.mc $(BUILD)/cache_expstab2/lib/mod.mc
	@cp $(BUILD)/cache_expstab/app/main.mc $(BUILD)/cache_expstab2/app/main.mc
	./modc build -M $(BUILD)/cache_expstab2 $(BUILD)/cache_expstab2/app/main.mc \
		-o $(BUILD)/cache_expstab2/out
	@cmp -s $(BUILD)/cache_expstab/lib/.pkg.mc $(BUILD)/cache_expstab2/lib/.pkg.mc
	@grep -F 'iface =' $(BUILD)/cache_expstab/lib/.pkg.meta >$(BUILD)/cache_expstab/iface1.txt
	@grep -F 'iface =' $(BUILD)/cache_expstab2/lib/.pkg.meta >$(BUILD)/cache_expstab/iface2.txt
	@cmp -s $(BUILD)/cache_expstab/iface1.txt $(BUILD)/cache_expstab/iface2.txt
	# --- cache: [[retains]] survives .pkg.mc round-trip ---
	@rm -rf $(BUILD)/cache_retains
	@mkdir -p $(BUILD)/cache_retains/lib $(BUILD)/cache_retains/app
	@printf '%s\n' 'int *slot;' \
		'void keep([[retains]] int *p) { slot = p; }' \
		'int *id(int *p) { return p; }' \
		> $(BUILD)/cache_retains/lib/mod.mc
	@printf '%s\n' '#include <lib>' \
		'int g_x;' \
		'int main() { keep(&g_x); return id(&g_x) == &g_x ? 0 : 1; }' \
		> $(BUILD)/cache_retains/app/main.mc
	./modc build -M $(BUILD)/cache_retains $(BUILD)/cache_retains/app/main.mc \
		-o $(BUILD)/cache_retains/out
	@grep -Fq '[[retains]]' $(BUILD)/cache_retains/lib/.pkg.mc
	@printf '%s\n' '#include <lib>' \
		'int bad() { int x = 0; keep(&x); return 0; }' \
		> $(BUILD)/cache_retains/app/main.mc
	@./modc build -M $(BUILD)/cache_retains $(BUILD)/cache_retains/app/main.mc \
		-o $(BUILD)/cache_retains/bad 2>$(BUILD)/cache_retains/bad.err; \
		test $$? -ne 0; \
		grep -q "\[\[retains\]\] parameter" $(BUILD)/cache_retains/bad.err
	$(BUILD)/cache_retains/out
	# --- iface: function-pointer fields/params/globals use C declarator form ---
	@rm -rf $(BUILD)/iface_fnptr
	@mkdir -p $(BUILD)/iface_fnptr/roots/fnpkg $(BUILD)/iface_fnptr/app
	@printf '%s\n' \
		'struct Widget { int x; };' \
		'void (*g_cb)(Widget*);' \
		'struct Button { void (*on_click_fn)(Widget*); };' \
		'void set_handler(void (*fn)(Widget*), Button* b) { b.on_click_fn = fn; }' \
		'void (Button* b).on_edit(void (*fn)(void*), void* user) {' \
		'	(void)b; (void)fn; (void)user;' \
		'}' \
		> $(BUILD)/iface_fnptr/roots/fnpkg/mod.mc
	@printf '%s\n' \
		'#include <fnpkg>' \
		'void cb(Widget* w) { (void)w; }' \
		'int main() {' \
		'	Button b = { .on_click_fn = cb };' \
		'	set_handler(cb, &b);' \
		'	b.on_edit(0, 0);' \
		'	return 0;' \
		'}' \
		> $(BUILD)/iface_fnptr/app/main.mc
	./modc build -M $(BUILD)/iface_fnptr/roots $(BUILD)/iface_fnptr/app/main.mc \
		-o $(BUILD)/iface_fnptr/out
	@grep -Fq 'void (*on_click_fn)(Widget*)' $(BUILD)/iface_fnptr/roots/fnpkg/.pkg.mc
	@grep -Fq 'void (*g_cb)(Widget*)' $(BUILD)/iface_fnptr/roots/fnpkg/.pkg.mc
	@grep -Fq 'void (*fn)(Widget*)' $(BUILD)/iface_fnptr/roots/fnpkg/.pkg.mc
	@grep -Fq 'void (*fn)(void*)' $(BUILD)/iface_fnptr/roots/fnpkg/.pkg.mc
	@! grep -Fq 'void (*)(' $(BUILD)/iface_fnptr/roots/fnpkg/.pkg.mc
	# Cache hit reloads .pkg.mc (fnptr declarators must parse).
	./modc build -v -M $(BUILD)/iface_fnptr/roots $(BUILD)/iface_fnptr/app/main.mc \
		-o $(BUILD)/iface_fnptr/out2 2>&1 | tee $(BUILD)/iface_fnptr/hit.log
	@grep -q 'cache hit pkg fnpkg' $(BUILD)/iface_fnptr/hit.log
	$(BUILD)/iface_fnptr/out2
	# --- cache: MODC_SYSINCLUDE / MODC_INCLUDE change must miss ---
	@rm -rf $(BUILD)/cache_sysinc
	@mkdir -p $(BUILD)/cache_sysinc/inc_a $(BUILD)/cache_sysinc/inc_b \
		$(BUILD)/cache_sysinc/modc_a $(BUILD)/cache_sysinc/modc_b \
		$(BUILD)/cache_sysinc/app
	# MODC_INCLUDE replaces host stubs; seed both trees so crash can rebuild.
	@cp -R src/host/include/. $(BUILD)/cache_sysinc/modc_a/
	@cp -R src/host/include/. $(BUILD)/cache_sysinc/modc_b/
	@printf '%s\n' 'enum { SYSINC_VAL = 1 };' > $(BUILD)/cache_sysinc/inc_a/sysval.h
	@printf '%s\n' 'enum { SYSINC_VAL = 2 };' > $(BUILD)/cache_sysinc/inc_b/sysval.h
	@printf '%s\n' 'enum { MODCINC_VAL = 10 };' > $(BUILD)/cache_sysinc/modc_a/modcval.h
	@printf '%s\n' 'enum { MODCINC_VAL = 20 };' > $(BUILD)/cache_sysinc/modc_b/modcval.h
	@printf '%s\n' '#include <sysval.h>' '#include <modcval.h>' \
		'int main() { return SYSINC_VAL + MODCINC_VAL == 11 ? 0 : 1; }' \
		> $(BUILD)/cache_sysinc/app/main.mc
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_a \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_a \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out
	$(BUILD)/cache_sysinc/out
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_a \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_a \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out -v 2>&1 \
		| tee $(BUILD)/cache_sysinc/hit.log
	@grep -q 'cache hit' $(BUILD)/cache_sysinc/hit.log
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_b \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_a \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out -v 2>&1 \
		| tee $(BUILD)/cache_sysinc/sysmiss.log
	@grep -q 'cache miss' $(BUILD)/cache_sysinc/sysmiss.log
	@printf '%s\n' '#include <sysval.h>' '#include <modcval.h>' \
		'int main() { return SYSINC_VAL + MODCINC_VAL == 12 ? 0 : 1; }' \
		> $(BUILD)/cache_sysinc/app/main.mc
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_b \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_a \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out
	$(BUILD)/cache_sysinc/out
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_b \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_b \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out2 -v 2>&1 \
		| tee $(BUILD)/cache_sysinc/modcmiss.log
	@grep -q 'cache miss' $(BUILD)/cache_sysinc/modcmiss.log
	@printf '%s\n' '#include <sysval.h>' '#include <modcval.h>' \
		'int main() { return SYSINC_VAL + MODCINC_VAL == 22 ? 0 : 1; }' \
		> $(BUILD)/cache_sysinc/app/main.mc
	MODC_NO_SYSTEM_INCLUDES=1 MODC_SYSINCLUDE=$(BUILD)/cache_sysinc/inc_b \
		MODC_INCLUDE=$(BUILD)/cache_sysinc/modc_b \
		./modc build $(BUILD)/cache_sysinc/app/main.mc -o $(BUILD)/cache_sysinc/out2
	$(BUILD)/cache_sysinc/out2
	# --- cache: nested package headers participate in impl hash ---
	@rm -rf $(BUILD)/cache_nested
	@mkdir -p $(BUILD)/cache_nested/pkg/sub $(BUILD)/cache_nested/app
	@printf '%s\n' 'enum { NEST = 3 };' > $(BUILD)/cache_nested/pkg/sub/nest.h
	@printf '%s\n' '#include "sub/nest.h"' 'int nest_val() { return NEST; }' \
		> $(BUILD)/cache_nested/pkg/mod.mc
	@printf '%s\n' '#include <pkg>' 'int main() { return nest_val() == 3 ? 0 : 1; }' \
		> $(BUILD)/cache_nested/app/main.mc
	./modc build -M $(BUILD)/cache_nested $(BUILD)/cache_nested/app/main.mc \
		-o $(BUILD)/cache_nested/out
	$(BUILD)/cache_nested/out
	@printf '%s\n' 'enum { NEST = 9 };' > $(BUILD)/cache_nested/pkg/sub/nest.h
	./modc build -M $(BUILD)/cache_nested $(BUILD)/cache_nested/app/main.mc \
		-o $(BUILD)/cache_nested/out -v 2>&1 | tee $(BUILD)/cache_nested/miss.log
	@grep -q 'cache miss pkg pkg' $(BUILD)/cache_nested/miss.log
	@printf '%s\n' '#include <pkg>' 'int main() { return nest_val() == 9 ? 0 : 1; }' \
		> $(BUILD)/cache_nested/app/main.mc
	./modc build -M $(BUILD)/cache_nested $(BUILD)/cache_nested/app/main.mc \
		-o $(BUILD)/cache_nested/out
	$(BUILD)/cache_nested/out
	# --- format goldens ---
	cp test/format/messy.mc $(BUILD)/format_messy.mc
	./modc format $(BUILD)/format_messy.mc
	diff -u test/format/want.mc $(BUILD)/format_messy.mc
	cp test/format/str_style.mc $(BUILD)/format_str_style.mc
	./modc format $(BUILD)/format_str_style.mc
	diff -u test/format/want_str_style.mc $(BUILD)/format_str_style.mc
	# --- doc ---
	./modc doc -M test docpkg | grep -q 'add returns the sum'
	./modc doc -M test docpkg.add | grep -q 'add(int a, int b)'
	@./modc doc -M test docpkg | grep -Fq 'struct Point'
	@./modc doc -M test docpkg | grep -Fq 'Point is a 2D coordinate'
	@./modc doc -M test docpkg | grep -Fq 'enum Color'
	@./modc doc -M test docpkg | grep -Fq 'Color is a primary palette'
	@./modc doc -M test docpkg | grep -Fq 'DocPkgMax = 8'
	@./modc doc -M test docpkg.Point | grep -Fq 'struct Point'
	@./modc doc -M test docpkg.Point | grep -Fq 'Point is a 2D coordinate'
	@./modc doc --check -M test docpkg.Point >/dev/null 2>&1; test $$? -eq 0
	@./modc doc --check -M test docpkg.Color >/dev/null 2>&1; test $$? -eq 0
	@./modc doc -M test docpkg | grep -Fq '(Point* p).origin()'
	@./modc doc -M test docpkg | grep -Fq '(Point* p).coords() -> (int, int)'
	@! ./modc doc -M test docpkg | grep -q '__Tuple'
	@./modc doc -M test docpkg | grep -Fq '[[provides]] point_new()'
	@./modc doc -M test docpkg | grep -Fq '([[releases]] Point* p).drop()'
	@./modc doc -M test docpkg | grep -Fq 'point_eq(const Point* a, const? Point* b)'
	@./modc doc str | grep -Fq '[[provides]] str_dup(const char[..] src)'
	@./modc doc str | grep -Fq 'str_free([[releases]] char[..]* s)'
	# Implicit cwd package path: sibling imports without -M .
	@(cd test/docapp && ../../modc doc beta | grep -Fq 'beta_val()')
	@(cd test/docapp && ../../modc doc . | grep -Fq 'Local packages:')
	@(cd test/docapp && ../../modc doc . | grep -Fq 'Document one with: modc doc <pkg>')
	# Local-packages hint uses -M when the documented dir is not cwd.
	@./modc doc test/docapp | grep -Fq 'Document one with: modc doc -M test/docapp <pkg>'
	# Bare modc doc is the documentation hub (not cwd package).
	@./modc doc | grep -Fq 'documentation hub'
	@./modc doc | grep -Fq 'modc doc str | path | fs | os | tty | crash | net | utf8 | term'
	@./modc doc | grep -Fq 'modc doc guide'
	# Hub lists shipped guides live from docs/.
	@./modc doc | grep -Fq 'quickstart'
	@./modc doc | grep -Fq 'memory'
	# Shipped guides (in-tree docs/ via modc_pkg).
	@./modc doc guide | grep -Fq 'quickstart'
	@./modc doc guide quickstart | grep -Fq 'modc doc'
	@./modc doc guide.quickstart | grep -Fq 'modc doc'
	@./modc doc guide README | grep -Fq '%C documentation'
	# Topic pages point at same-named or aliased long guides.
	@./modc doc defer | grep -Fq 'modc doc guide defer'
	@./modc doc escape | grep -Fq 'modc doc guide memory'
	@./modc doc pool | grep -Fq 'modc doc guide memory'
	@./modc doc slice | grep -Fq 'modc doc guide arrays'
	@./modc doc packages | grep -Fq 'modc doc guide packages'
	@./modc doc switch | grep -Fq 'modc doc guide dialect'
	@./modc doc struct | grep -Fq 'modc doc guide struct'
	@./modc doc methods | grep -Fq 'live T*'
	# Stable order: types before funcs; names sorted (Color before Point; coords before origin).
	@./modc doc -M test docpkg | awk '/^enum Color/{c=NR} /^struct Point/{p=NR} /^\(Point\* p\)\.coords/{co=NR} /^\(Point\* p\)\.origin/{o=NR} /^add\(/{a=NR} END{exit !(c&&p&&co&&o&&a&&c<p&&p<co&&co<o&&o<a)}'
	@./modc doc -M test docpkg | grep -Fq 'Language topics: modc doc topics'
	@! ./modc doc -M test docpkg.add | grep -q 'Language topics:'
	@! ./modc doc -M test docpkg | grep -q '^FILE\*'
	@! ./modc doc -M test docpkg | grep -q '__modc_'
	# --check: undoc'd exports fail; documented symbol is clean
	@./modc doc --check -M test docpkg >/dev/null 2>$(BUILD)/doc_check.err; test $$? -ne 0
	@grep -Fq "undoc'd export" $(BUILD)/doc_check.err
	@./modc doc --check -M test docpkg.add >/dev/null 2>$(BUILD)/doc_check_add.err; test $$? -eq 0
	@./modc doc --check -M test docpkg.point_eq >/dev/null 2>$(BUILD)/doc_check_eq.err; test $$? -ne 0
	@grep -Fq "undoc'd export 'point_eq'" $(BUILD)/doc_check_eq.err
	# Stdlib packages are fully documented (or package-private).
	@./modc doc --check str >/dev/null
	@./modc doc --check path >/dev/null
	@./modc doc --check fs >/dev/null
	@./modc doc --check os >/dev/null
	@./modc doc --check tty >/dev/null
	@./modc doc --check crash >/dev/null
	@./modc doc str.str_dup | grep -Fq 'Malloc a copy of src'
	# Color: piped auto is plain; --color=always emits SGR; never stays plain
	@! ./modc doc str.str_dup | grep -Fq "$$(printf '\033')"
	@./modc doc --color=always str.str_dup | grep -Fq "$$(printf '\033')"
	@! ./modc doc --color=never str.str_dup | grep -Fq "$$(printf '\033')"
	@./modc build --color=always test/const_fail.mc -o $(BUILD)/color_fail >/dev/null 2>$(BUILD)/color_fail.err; test $$? -ne 0
	@grep -Fq 'error:' $(BUILD)/color_fail.err
	@grep -Fq 'modc doc const' $(BUILD)/color_fail.err
	@grep -Fq "$$(printf '\033')" $(BUILD)/color_fail.err
	# --- includes: -F link + hermetic nosys ---
	./modc build -Ftest/fwk_root test/fwk_include_ok.mc -o $(BUILD)/fwk_include-bin
	$(BUILD)/fwk_include-bin
	@./modc check test/sys_include_run.mc >$(BUILD)/bad_nosys.out 2>&1; test $$? -ne 0
	@grep -Fq 'cannot find include file modc_system_probe.h' $(BUILD)/bad_nosys.out
	# --- CalVer pkg stamp: mismatch warns; matching / missing stay quiet ---
	@rm -rf $(BUILD)/verstamp && mkdir -p $(BUILD)/verstamp/pkg
	@printf '1999.01.01\n' >$(BUILD)/verstamp/VERSION
	@MODC_PKG=$(BUILD)/verstamp/pkg ./modc -V >$(BUILD)/verstamp.out 2>$(BUILD)/verstamp.err
	@grep -q 'stdlib at' $(BUILD)/verstamp.err
	@grep -q '1999.01.01' $(BUILD)/verstamp.err
	@printf '$(MODC_VERSION)\n' >$(BUILD)/verstamp/VERSION
	@MODC_PKG=$(BUILD)/verstamp/pkg ./modc -V >$(BUILD)/verstamp_ok.out 2>$(BUILD)/verstamp_ok.err
	@! grep -q 'stdlib at' $(BUILD)/verstamp_ok.err
	@grep -q '$(MODC_VERSION)' $(BUILD)/verstamp_ok.out
	# --- readonly stdlib freeze: bad knobs + unwritable dir → shipped hit ---
	@rm -rf $(BUILD)/cache_rofreeze
	@mkdir -p $(BUILD)/cache_rofreeze/pkg/lib $(BUILD)/cache_rofreeze/app
	@printf '%s\n' 'int lib_val() { return 3; }' >$(BUILD)/cache_rofreeze/pkg/lib/mod.mc
	@printf '%s\n' '#include <lib>' \
		'int main() { return lib_val() == 3 ? 0 : 1; }' \
		>$(BUILD)/cache_rofreeze/app/main.mc
	MODC_PKG=$(BUILD)/cache_rofreeze/pkg ./modc build \
		$(BUILD)/cache_rofreeze/app/main.mc -o $(BUILD)/cache_rofreeze/out
	$(BUILD)/cache_rofreeze/out
	@test -f $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@test -f $(BUILD)/cache_rofreeze/pkg/lib/.pkg.o
	@cp $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta $(BUILD)/cache_rofreeze/lib.meta.bak
	@cp $(BUILD)/cache_rofreeze/pkg/lib/.pkg.o $(BUILD)/cache_rofreeze/lib.o.bak
	@printf '%s\n' 'knobs = 0000000000000000' >$(BUILD)/cache_rofreeze/badknob.txt
	@awk 'BEGIN{done=0} /^knobs =/{print "knobs = 0000000000000000"; done=1; next} {print} END{exit done?0:1}' \
		$(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta >$(BUILD)/cache_rofreeze/lib.meta.bad
	@mv $(BUILD)/cache_rofreeze/lib.meta.bad $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@chmod a-w $(BUILD)/cache_rofreeze/pkg/lib $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta \
		$(BUILD)/cache_rofreeze/pkg/lib/.pkg.mc $(BUILD)/cache_rofreeze/pkg/lib/.pkg.o \
		$(BUILD)/cache_rofreeze/pkg/lib/mod.mc
	MODC_PKG=$(BUILD)/cache_rofreeze/pkg ./modc build -v \
		$(BUILD)/cache_rofreeze/app/main.mc -o $(BUILD)/cache_rofreeze/out \
		2>&1 | tee $(BUILD)/cache_rofreeze/freeze.log
	@grep -q 'cache hit pkg lib' $(BUILD)/cache_rofreeze/freeze.log
	@grep -Fq 'knobs = 0000000000000000' $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@grep -Eq '^compat = [0-9a-f]{16}$$' $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@cmp -s $(BUILD)/cache_rofreeze/pkg/lib/.pkg.o $(BUILD)/cache_rofreeze/lib.o.bak
	$(BUILD)/cache_rofreeze/out
	@chmod -R u+w $(BUILD)/cache_rofreeze/pkg/lib
	# Bad knobs + bad compat must not take the read-only stdlib shortcut.
	@cp $(BUILD)/cache_rofreeze/lib.meta.bak $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@awk '/^knobs =/{print "knobs = 0000000000000000"; next} /^compat =/{print "compat = 0000000000000000"; next} {print}' \
		$(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta >$(BUILD)/cache_rofreeze/lib.meta.badcompat
	@mv $(BUILD)/cache_rofreeze/lib.meta.badcompat $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta
	@chmod a-w $(BUILD)/cache_rofreeze/pkg/lib $(BUILD)/cache_rofreeze/pkg/lib/.pkg.meta \
		$(BUILD)/cache_rofreeze/pkg/lib/.pkg.mc $(BUILD)/cache_rofreeze/pkg/lib/.pkg.o \
		$(BUILD)/cache_rofreeze/pkg/lib/mod.mc
	@MODC_PKG=$(BUILD)/cache_rofreeze/pkg ./modc build -v \
		$(BUILD)/cache_rofreeze/app/main.mc -o $(BUILD)/cache_rofreeze/out2 \
		>$(BUILD)/cache_rofreeze/compat.log 2>&1; test $$? -ne 0
	@grep -q 'cache miss graph' $(BUILD)/cache_rofreeze/compat.log
	@grep -q 'failed to write meta' $(BUILD)/cache_rofreeze/compat.log
	@chmod -R u+w $(BUILD)/cache_rofreeze/pkg/lib
	# --- install: MODC_BIN destination + runnable binary ---
	@rm -rf $(BUILD)/install_bin
	@mkdir -p $(BUILD)/install_bin
	MODC_BIN=$(BUILD)/install_bin ./modc install test/cli_build_test.mc
	@test -x $(BUILD)/install_bin/cli_build_test
	$(BUILD)/install_bin/cli_build_test
	# --- --format=json: NDJSON diagnostics (no caret / human chrome) ---
	@./modc build --format=json test/const_fail.mc -o $(BUILD)/fmt_json_bin \
		>/dev/null 2>$(BUILD)/fmt_json.err; test $$? -ne 0
	@grep -q '"type":"error"' $(BUILD)/fmt_json.err
	@grep -q '"message":' $(BUILD)/fmt_json.err
	@! grep -q 'error: ' $(BUILD)/fmt_json.err
	@! grep -q '\^' $(BUILD)/fmt_json.err
	@./modc build -v --format=json test/cli_build_test.mc -o $(BUILD)/fmt_json_ok \
		>/dev/null 2>$(BUILD)/fmt_json_ok.err
	@grep -q '"type":"info"' $(BUILD)/fmt_json_ok.err
	$(BUILD)/fmt_json_ok
	# --- langdoc: topics index + error footnotes ---
	./modc doc topics | grep -q '^  defer '
	./modc doc defer | grep -q 'block-scoped LIFO cleanup'
	@./modc build test/goto_over_defer_fail.mc -o $(BUILD)/goto_defer_fail >/dev/null 2>$(BUILD)/goto_defer_fail.err; test $$? -ne 0
	@grep -Fq 'goto jumps over a defer' $(BUILD)/goto_defer_fail.err
	@grep -Fq 'note: modc doc defer' $(BUILD)/goto_defer_fail.err
	@./modc build test/const_lit_ranged_fail.mc -o $(BUILD)/const_lit_fail >/dev/null 2>$(BUILD)/const_lit_fail.err; test $$? -ne 0
	@grep -Fq 'note: modc doc const' $(BUILD)/const_lit_fail.err
	@./modc doc pool | grep -Fq 'p.reset()'
	@./modc build test/method_recv_null_fail.mc -o $(BUILD)/method_recv_null_fail >/dev/null 2>$(BUILD)/method_recv_null_fail.err; test $$? -ne 0
	@grep -Fq 'note: modc doc methods' $(BUILD)/method_recv_null_fail.err

install: $(MODC)
	install -d -m 755 $(DESTDIR)$(BINDIR) $(DESTDIR)$(MODCLIB)/include $(DESTDIR)$(MODCLIB)/pkg $(DESTDIR)$(MODCLIB)/docs
	install -m 755 $(MODC) $(DESTDIR)$(BINDIR)/modc
	cp -R $(HOST)/. $(DESTDIR)$(MODCLIB)/include/
	rm -rf $(DESTDIR)$(MODCLIB)/pkg/str $(DESTDIR)$(MODCLIB)/pkg/arena \
		$(DESTDIR)$(MODCLIB)/pkg/path $(DESTDIR)$(MODCLIB)/pkg/fs \
		$(DESTDIR)$(MODCLIB)/pkg/os $(DESTDIR)$(MODCLIB)/pkg/tty \
		$(DESTDIR)$(MODCLIB)/pkg/crash $(DESTDIR)$(MODCLIB)/pkg/utf8 \
		$(DESTDIR)$(MODCLIB)/pkg/term $(DESTDIR)$(MODCLIB)/pkg/net \
		$(DESTDIR)$(MODCLIB)/pkg/event $(DESTDIR)$(MODCLIB)/pkg/http \
		$(DESTDIR)$(MODCLIB)/pkg/json $(DESTDIR)$(MODCLIB)/pkg/url \
		$(DESTDIR)$(MODCLIB)/pkg/rand
	cp -R $(ROOT)/str $(DESTDIR)$(MODCLIB)/pkg/str
	cp -R $(ROOT)/path $(DESTDIR)$(MODCLIB)/pkg/path
	cp -R $(ROOT)/fs $(DESTDIR)$(MODCLIB)/pkg/fs
	cp -R $(ROOT)/os $(DESTDIR)$(MODCLIB)/pkg/os
	cp -R $(ROOT)/tty $(DESTDIR)$(MODCLIB)/pkg/tty
	cp -R $(ROOT)/crash $(DESTDIR)$(MODCLIB)/pkg/crash
	cp -R $(ROOT)/utf8 $(DESTDIR)$(MODCLIB)/pkg/utf8
	cp -R $(ROOT)/term $(DESTDIR)$(MODCLIB)/pkg/term
	cp -R $(ROOT)/net $(DESTDIR)$(MODCLIB)/pkg/net
	cp -R $(ROOT)/http $(DESTDIR)$(MODCLIB)/pkg/http
	cp -R $(ROOT)/json $(DESTDIR)$(MODCLIB)/pkg/json
	cp -R $(ROOT)/url $(DESTDIR)$(MODCLIB)/pkg/url
	cp -R $(ROOT)/rand $(DESTDIR)$(MODCLIB)/pkg/rand
	rm -rf $(DESTDIR)$(MODCLIB)/docs
	mkdir -p $(DESTDIR)$(MODCLIB)/docs
	cp $(ROOT)/docs/*.md $(DESTDIR)$(MODCLIB)/docs/
	# Paired with MODC_VERSION in the binary — mismatch warns at startup.
	printf '%s\n' "$(MODC_VERSION)" >$(DESTDIR)$(MODCLIB)/VERSION
	chmod 644 $(DESTDIR)$(MODCLIB)/VERSION
	# cp -R keeps the source tree's modes (often 600/700 under Dropbox); normalize.
	find $(DESTDIR)$(MODCLIB)/include $(DESTDIR)$(MODCLIB)/pkg $(DESTDIR)$(MODCLIB)/docs -type d -exec chmod 755 {} +
	find $(DESTDIR)$(MODCLIB)/include $(DESTDIR)$(MODCLIB)/pkg $(DESTDIR)$(MODCLIB)/docs -type f -exec chmod 644 {} +
	# Source-tree .pkg.meta knobs include the build-tree driver/include paths.
	# Rebuild once with the installed binary from an empty cwd so .pkg.* match
	# the installed prefix. MODC_PKG/INCLUDE pin DESTDIR staging trees.
	# Readonly stdlib freeze still covers knob drift (cc/qbe) for non-root users.
	@tmpdir=`mktemp -d` && \
	  printf '%s\n' \
	    '#include <str>' \
	    '#include <path>' \
	    '#include <fs>' \
	    '#include <os>' \
	    '#include <tty>' \
	    '#include <crash>' \
	    '#include <utf8>' \
	    '#include <term>' \
	    '#include <net>' \
	    '#include <http>' \
	    '#include <json>' \
	    '#include <url>' \
	    '#include <rand>' \
	    'int main() { return 0; }' >$$tmpdir/stamp.mc && \
	  (cd $$tmpdir && \
	    MODC_PKG=$(DESTDIR)$(MODCLIB)/pkg \
	    MODC_INCLUDE=$(DESTDIR)$(MODCLIB)/include \
	    $(DESTDIR)$(BINDIR)/modc build --prebuild stamp.mc) && \
	  rm -rf $$tmpdir && \
	  find $(DESTDIR)$(MODCLIB)/pkg -type d -exec chmod 755 {} + && \
	  find $(DESTDIR)$(MODCLIB)/pkg -type f -exec chmod 644 {} +

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/modc
	rm -rf $(DESTDIR)$(MODCLIB)

# Rebuild with AddressSanitizer / UBSan (clears prior objs first).
asan:
	$(MAKE) clean
	$(MAKE) all ASAN=1

ubsan:
	$(MAKE) clean
	$(MAKE) all UBSAN=1

clean:
	rm -rf $(BUILD) $(MODC)
