/*
 * POSIX <pwd.h> for %C — declaration-only; host libc at link.
 * Minimal: only pw_name (first field) is read by os_username.
 */
#pragma once

#include <sys/types.h>

struct passwd {
	char *pw_name;
};

struct passwd *getpwuid(uid_t uid);
