// JSON stringify into the caller's pool.
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <utf8>

static char json_hex_digit(unsigned int value) {
	return (char)(value < 10 ? ('0' + value) : ('a' + (value - 10)));
}

static bool json_append_bytes([[region]] Pool* p, char[..]* buffer, const char[..] bytes) {
	if (len(bytes) == 0) {
		return true;
	}
	return p.append(buffer, bytes);
}

static bool json_append_escaped([[region]] Pool* p, char[..]* buffer, const char[..] value) {
	size_t i = 0;
	size_t nbytes = len(value);

	if (!json_append_bytes(p, buffer, "\"")) {
		return false;
	}
	while (i < nbytes) {
		char c = value[i];
		switch (c) {
		case '"':
			if (!json_append_bytes(p, buffer, "\\\"")) {
				return false;
			}
			i++;
			break;
		case '\\':
			if (!json_append_bytes(p, buffer, "\\\\")) {
				return false;
			}
			i++;
			break;
		case '\b':
			if (!json_append_bytes(p, buffer, "\\b")) {
				return false;
			}
			i++;
			break;
		case '\f':
			if (!json_append_bytes(p, buffer, "\\f")) {
				return false;
			}
			i++;
			break;
		case '\n':
			if (!json_append_bytes(p, buffer, "\\n")) {
				return false;
			}
			i++;
			break;
		case '\r':
			if (!json_append_bytes(p, buffer, "\\r")) {
				return false;
			}
			i++;
			break;
		case '\t':
			if (!json_append_bytes(p, buffer, "\\t")) {
				return false;
			}
			i++;
			break;
		default:
			if ((c & 0xFF) < 0x20) {
				char escape[6] = {
					0
				};
				escape[0] = '\\';
				escape[1] = 'u';
				escape[2] = '0';
				escape[3] = '0';
				escape[4] = json_hex_digit((unsigned int)((c & 0xFF) >> 4));
				escape[5] = json_hex_digit((unsigned int)(c & 0x0F));
				if (!json_append_bytes(p, buffer, ranged(escape, 6))) {
					return false;
				}
				i++;
				break;
			}
			if ((c & 0xFF) < 0x80) {
				if (!p.push(buffer, c)) {
					return false;
				}
				i++;
				break;
			}
			{
				size_t available = (nbytes - i) >= 4 ? 4 : (nbytes - i);
				auto (_, used) = ranged(ptr(value) + i, available).decode_strict(0);
				if (used == 0) {
					return false;
				}
				if (!json_append_bytes(p, buffer, ranged(ptr(value) + i, used))) {
					return false;
				}
				i = i + used;
			}
			break;
		}
	}
	return json_append_bytes(p, buffer, "\"");
}

static bool json_stringify_value([[region]] Pool* p, char[..]* buffer, const JsonValue* value) {
	size_t i = 0;

	if (p == NULL || buffer == NULL || value == NULL) {
		return false;
	}
	switch (value.type) {
	case JsonNull:
		return json_append_bytes(p, buffer, "null");
	case JsonBool:
		if (value.boolean) {
			return json_append_bytes(p, buffer, "true");
		}
		return json_append_bytes(p, buffer, "false");
	case JsonNumber:
		return json_append_bytes(p, buffer, value.text);
	case JsonString:
		return json_append_escaped(p, buffer, value.text);
	case JsonArray:
		if (!json_append_bytes(p, buffer, "[")) {
			return false;
		}
		for (; i < len(value.items); i++) {
			if (i != 0 && !json_append_bytes(p, buffer, ",")) {
				return false;
			}
			if (!json_stringify_value(p, buffer, value.items[i])) {
				return false;
			}
		}
		return json_append_bytes(p, buffer, "]");
	case JsonObject:
		if (!json_append_bytes(p, buffer, "{")) {
			return false;
		}
		for (; i < len(value.entries); i++) {
			if (i != 0 && !json_append_bytes(p, buffer, ",")) {
				return false;
			}
			if (!json_append_escaped(p, buffer, value.entries[i].key)) {
				return false;
			}
			if (!json_append_bytes(p, buffer, ":")) {
				return false;
			}
			if (!json_stringify_value(p, buffer, value.entries[i].value)) {
				return false;
			}
		}
		return json_append_bytes(p, buffer, "}");
	}
	return false;
}

// Compact JSON text for value. Empty slice on failure.
(char[..], JsonError) (const JsonValue* value).stringify([[region]] Pool* p) {
	char[..] empty = {
		0
	};
	char[..] buffer = {
		0
	};

	if (p == NULL) {
		return (empty, json_error(JsonInvalid, 1, 1, "null pool"));
	}
	if (!json_stringify_value(p, &buffer, value)) {
		return (empty, json_error(JsonInvalid, 1, 1, "stringify failed"));
	}
	return (buffer, json_ok());
}
