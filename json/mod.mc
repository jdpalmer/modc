// Pool-backed JSON values. Numbers keep their lexical form (lossless).
// All JsonValue* trees and stringify output live in the caller Pool*; they
// die with that pool (or p.reset / p.free). There is no json_free. Do not
// retain pointers past pool end. JsonError.message may be a literal or a
// pool view — treat it as short-lived diagnostic text.
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <utf8>

enum {
	JsonNull = 0,
	JsonBool = 1,
	JsonNumber = 2,
	JsonString = 3,
	JsonArray = 4,
	JsonObject = 5
};

enum {
	JsonOk = 0,
	JsonInvalid = 1,
	JsonMemory = 2,
	JsonLimit = 3
};

enum {
	JsonMaxDepth = 256
};

// code is the stable category; message is a diagnostic string literal or pool view.
struct JsonError {
	int code;
	size_t line;
	size_t column;
	const char[..] message;
};

struct JsonValue;

struct JsonEntry {
	char[..] key;
	JsonValue* value;
};

// text holds number lexical form or string bytes. items/entries are unused otherwise.
struct JsonValue {
	int type;
	bool boolean;
	char[..] text;
	JsonValue*[..] items;
	JsonEntry[..] entries;
};

static JsonError json_error(int code, size_t line, size_t column, const char[..] message) {
	JsonError e = {
		code,
		line,
		column,
		message
	};
	return e;
}

static JsonError json_ok() {
	return json_error(JsonOk, 1, 1, "");
}

static JsonValue* json_mint(Pool* p, int type) {
	JsonValue* v = p.alloc(JsonValue);
	if (v == NULL) {
		return NULL;
	}
	*v = (JsonValue){
		0
	};
	v.type = type;
	return v;
}

JsonValue* json_null(Pool* p) {
	if (p == NULL) {
		return NULL;
	}
	return json_mint(p, JsonNull);
}

JsonValue* json_bool(Pool* p, bool value) {
	if (p == NULL) {
		return NULL;
	}
	JsonValue* v = json_mint(p, JsonBool);
	if (v == NULL) {
		return NULL;
	}
	v.boolean = value;
	return v;
}

JsonValue* json_number(Pool* p, const char[..] lexical) {
	if (p == NULL) {
		return NULL;
	}
	JsonValue* v = json_mint(p, JsonNumber);
	if (v == NULL) {
		return NULL;
	}
	if (!p.copy(&v.text, lexical)) {
		return NULL;
	}
	return v;
}

JsonValue* json_string(Pool* p, const char[..] s) {
	if (p == NULL) {
		return NULL;
	}
	JsonValue* v = json_mint(p, JsonString);
	if (v == NULL) {
		return NULL;
	}
	if (len(s) != 0 && !p.copy(&v.text, s)) {
		return NULL;
	}
	return v;
}

JsonValue* json_array(Pool* p) {
	if (p == NULL) {
		return NULL;
	}
	return json_mint(p, JsonArray);
}

JsonValue* json_object(Pool* p) {
	if (p == NULL) {
		return NULL;
	}
	return json_mint(p, JsonObject);
}

bool (JsonValue* array).push(Pool* p, JsonValue* item) {
	if (p == NULL || item == NULL || array.type != JsonArray) {
		return false;
	}
	return p.push(&array.items, item);
}

static JsonEntry* json_object_find(JsonValue* object, const char[..] key) {
	if (object == NULL || object.type != JsonObject) {
		return NULL;
	}
	for (size_t i = 0; i < len(object.entries); i++) {
		if (object.entries[i].key.eq(key)) {
			return &object.entries[i];
		}
	}
	return NULL;
}

bool (JsonValue* object).set(Pool* p, const char[..] key, [[retains]] JsonValue* value) {
	if (p == NULL || value == NULL || object.type != JsonObject) {
		return false;
	}
	JsonEntry* existing = json_object_find(object, key);
	if (existing != NULL) {
		existing.value = value;
		return true;
	}
	JsonEntry entry = {
		0
	};
	if (!p.copy(&entry.key, key)) {
		return false;
	}
	entry.value = value;
	return p.push(&object.entries, entry);
}

int (const JsonValue* v).kind() {
	return v.type;
}

(bool, bool) (const JsonValue* v).as_bool() {
	if (v.type != JsonBool) {
		return (false, false);
	}
	return (v.boolean, true);
}

(const char[..], bool) (const JsonValue* v).as_string() {
	const char[..] empty = {
		0
	};
	if (v.type != JsonString) {
		return (empty, false);
	}
	return (v.text, true);
}

// Lexical number text as stored at parse/construction time.
(const char[..], bool) (const JsonValue* v).as_number() {
	const char[..] empty = {
		0
	};
	if (v.type != JsonNumber) {
		return (empty, false);
	}
	return (v.text, true);
}

// Whole decimal integer in text; rejects '.', 'e', and overflow.
(int64_t, bool) (const JsonValue* v).as_i64() {
	if (v.type != JsonNumber) {
		return (0, false);
	}
	const char[..] text = v.text;
	size_t n = len(text);
	size_t i = 0;
	bool neg = false;
	uint64_t acc = 0;

	if (n == 0) {
		return (0, false);
	}
	if (text[0] == '-') {
		neg = true;
		i = 1;
		if (i >= n) {
			return (0, false);
		}
	}
	if (text[i] == '0' && i + 1 != n) {
		return (0, false);
	}
	for (; i < n; i++) {
		char c = text[i];
		uint64_t umax = (uint64_t)0 - 1;
		if (c < '0' || c > '9') {
			return (0, false);
		}
		uint64_t digit = c - '0';
		if (acc > (umax / 10)) {
			return (0, false);
		}
		acc = acc * 10;
		if (digit > umax - acc) {
			return (0, false);
		}
		acc = acc + digit;
	}
	if (neg) {
		uint64_t min_mag = (uint64_t)9223372036854775807L + 1;
		if (acc > min_mag) {
			return (0, false);
		}
		if (acc == min_mag) {
			return (-9223372036854775807L - 1, true);
		}
		return (-(int64_t)acc, true);
	}
	if (acc > (uint64_t)9223372036854775807L) {
		return (0, false);
	}
	return ((int64_t)acc, true);
}

size_t (const JsonValue* v).len() {
	if (v.type == JsonArray) {
		return len(v.items);
	}
	if (v.type == JsonObject) {
		return len(v.entries);
	}
	return 0;
}

JsonValue* (const JsonValue* array).at(size_t index) {
	if (array.type != JsonArray || index >= len(array.items)) {
		return NULL;
	}
	return array.items[index];
}

(JsonValue*, bool) (const JsonValue* object).get(const char[..] key) {
	if (object.type != JsonObject) {
		return (NULL, false);
	}
	for (size_t i = 0; i < len(object.entries); i++) {
		if (object.entries[i].key.eq(key)) {
			return (object.entries[i].value, true);
		}
	}
	return (NULL, false);
}

(const char[..], JsonValue*, bool) (const JsonValue* object).entry_at(size_t index) {
	const char[..] empty = {
		0
	};
	if (object.type != JsonObject || index >= len(object.entries)) {
		return (empty, NULL, false);
	}
	return (object.entries[index].key, object.entries[index].value, true);
}
