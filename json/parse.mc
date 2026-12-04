// Recursive-descent JSON parser. Allocates into the caller's pool.
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

import "utf8";

struct JsonParser {
	Pool* p;
	const char* cursor;
	const char* end;
	size_t line;
	size_t column;
	size_t depth;
	JsonError error;
};

static void json_fail(JsonParser* parser, int code, const char[..] message) {
	if (parser == NULL || parser.error.code != JsonOk) {
		return;
	}
	parser.error = json_error(code, parser.line, parser.column, message);
}

static char json_peek(JsonParser* parser) {
	if (parser == NULL || parser.cursor >= parser.end) {
		return 0;
	}
	return *parser.cursor;
}

static bool json_take(JsonParser* parser, char* out) {
	if (parser == NULL || parser.cursor >= parser.end) {
		json_fail(parser, JsonInvalid, "Unexpected end of input");
		return false;
	}
	char c = *parser.cursor;
	parser.cursor++;
	if (c == '\n') {
		parser.line++;
		parser.column = 1;
	} else {
		parser.column++;
	}
	if (out != NULL) {
		*out = c;
	}
	return true;
}

static void json_skip_ws(JsonParser* parser) {
	for (;;) {
		char c = json_peek(parser);
		if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
			return;
		}
		(void)json_take(parser, NULL);
	}
}

static bool json_expect(JsonParser* parser, char want, const char[..] message) {
	char c = 0;

	if (!json_take(parser, &c)) {
		return false;
	}
	if (c != want) {
		json_fail(parser, JsonInvalid, message);
		return false;
	}
	return true;
}

static bool json_consume_literal(JsonParser* parser, const char* literal) {
	if (parser == NULL || literal == NULL) {
		return false;
	}
	while (*literal != 0) {
		char c = 0;
		if (!json_take(parser, &c)) {
			return false;
		}
		if (c != *literal) {
			json_fail(parser, JsonInvalid, "Invalid literal");
			return false;
		}
		literal++;
	}
	return true;
}

static bool json_parse_hex4(JsonParser* parser, uint16_t* value) {
	uint16_t acc = 0;

	if (parser == NULL || value == NULL) {
		return false;
	}
	for (int i = 0; i < 4; i++) {
		char c = 0;
		unsigned int nibble = 0;
		if (!json_take(parser, &c)) {
			return false;
		}
		if (c >= '0' && c <= '9') {
			nibble = (unsigned int)(c - '0');
		} else if (c >= 'a' && c <= 'f') {
			nibble = (unsigned int)(c - 'a' + 10);
		} else if (c >= 'A' && c <= 'F') {
			nibble = (unsigned int)(c - 'A' + 10);
		} else {
			json_fail(parser, JsonInvalid, "Invalid hex escape");
			return false;
		}
		acc = (uint16_t)((acc << 4) | nibble);
	}
	*value = acc;
	return true;
}

static bool json_append_utf8(JsonParser* parser, char[..]* buffer, uint32_t codepoint) {
	char bytes[4] = {
		0
	};
	size_t nbytes = utf8_encode_rune(codepoint, ranged(bytes, 4));

	if (nbytes == 0) {
		return false;
	}
	if (!parser.p.append(buffer, ranged(bytes, nbytes))) {
		json_fail(parser, JsonMemory, "Out of memory");
		return false;
	}
	return true;
}

static bool json_parse_string_into(JsonParser* parser, char[..]* buffer) {
	char c = 0;

	if (parser == NULL || buffer == NULL) {
		return false;
	}
	if (!json_expect(parser, '"', "Expected string")) {
		return false;
	}
	for (;;) {
		if (!json_take(parser, &c)) {
			return false;
		}
		if (c == '"') {
			return true;
		}
		if ((c & 0xFF) < 0x20) {
			json_fail(parser, JsonInvalid, "Unescaped control character in string");
			return false;
		}
		if (c != '\\') {
			if ((c & 0xFF) < 0x80) {
				if (!parser.p.push(buffer, c)) {
					json_fail(parser, JsonMemory, "Out of memory");
					return false;
				}
				continue;
			}
			{
				const char* char_start = parser.cursor - 1;
				size_t remaining = (size_t)(parser.end - char_start);
				size_t available = remaining >= 4 ? 4 : remaining;
				auto (_, used) = ranged(char_start, available).decode_strict(0);
				if (used == 0) {
					json_fail(parser, JsonInvalid, "Invalid UTF-8 in string");
					return false;
				}
				if (!parser.p.append(buffer, ranged(char_start, used))) {
					json_fail(parser, JsonMemory, "Out of memory");
					return false;
				}
				parser.cursor = char_start + used;
				parser.column = parser.column + (used - 1);
			}
			continue;
		}
		if (!json_take(parser, &c)) {
			return false;
		}
		switch (c) {
		case '"':
		case '\\':
		case '/':
			if (!parser.p.push(buffer, c)) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 'b':
			if (!parser.p.push(buffer, '\b')) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 'f':
			if (!parser.p.push(buffer, '\f')) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 'n':
			if (!parser.p.push(buffer, '\n')) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 'r':
			if (!parser.p.push(buffer, '\r')) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 't':
			if (!parser.p.push(buffer, '\t')) {
				json_fail(parser, JsonMemory, "Out of memory");
				return false;
			}
			break;
		case 'u': {
			uint16_t high = 0;
			uint16_t low = 0;
			uint32_t escaped = 0;
			if (!json_parse_hex4(parser, &high)) {
				return false;
			}
			if (high >= 0xD800 && high <= 0xDBFF) {
				if (!json_expect(parser, '\\', "Expected UTF-16 surrogate pair") ||
					!json_expect(parser, 'u', "Expected UTF-16 surrogate pair") ||
					!json_parse_hex4(parser, &low)) {
					json_fail(parser, JsonInvalid, "Expected UTF-16 surrogate pair");
					return false;
				}
				if (low < 0xDC00 || low > 0xDFFF) {
					json_fail(parser, JsonInvalid, "Invalid UTF-16 surrogate pair");
					return false;
				}
			} else if (high >= 0xDC00 && high <= 0xDFFF) {
				json_fail(parser, JsonInvalid, "Invalid UTF-16 surrogate pair");
				return false;
			}
			if (low == 0) {
				escaped = high;
			} else {
				escaped = (((uint32_t)high - 0xD800) << 10) +
					((uint32_t)low - 0xDC00) + 0x10000;
			}
			if (!json_append_utf8(parser, buffer, escaped)) {
				return false;
			}
			break;
		}
		default:
			json_fail(parser, JsonInvalid, "Invalid escape sequence");
			return false;
		}
	}
}

static bool json_digit(char c) {
	return c >= '0' && c <= '9';
}

// Validate JSON number grammar and copy the lexical span into the pool.
static JsonValue* json_parse_number_value(JsonParser* parser) {
	char[..] text = {
		0
	};

	if (parser == NULL) {
		return NULL;
	}
	const char* start = parser.cursor;
	if (json_peek(parser) == '-') {
		(void)json_take(parser, NULL);
	}
	{
		char c = json_peek(parser);
		if (!json_digit(c)) {
			json_fail(parser, JsonInvalid, "Invalid number");
			return NULL;
		}
		if (c == '0') {
			(void)json_take(parser, NULL);
		} else {
			while (json_digit(json_peek(parser))) {
				(void)json_take(parser, NULL);
			}
		}
	}
	if (json_peek(parser) == '.') {
		(void)json_take(parser, NULL);
		if (!json_digit(json_peek(parser))) {
			json_fail(parser, JsonInvalid, "Invalid number");
			return NULL;
		}
		while (json_digit(json_peek(parser))) {
			(void)json_take(parser, NULL);
		}
	}
	{
		char c = json_peek(parser);
		if (c == 'e' || c == 'E') {
			(void)json_take(parser, NULL);
			c = json_peek(parser);
			if (c == '+' || c == '-') {
				(void)json_take(parser, NULL);
			}
			if (!json_digit(json_peek(parser))) {
				json_fail(parser, JsonInvalid, "Invalid number");
				return NULL;
			}
			while (json_digit(json_peek(parser))) {
				(void)json_take(parser, NULL);
			}
		}
	}
	if (!parser.p.copy(&text, ranged(start, (size_t)(parser.cursor - start)))) {
		json_fail(parser, JsonMemory, "Out of memory");
		return NULL;
	}
	{
		JsonValue* v = json_mint(parser.p, JsonNumber);
		if (v == NULL) {
			json_fail(parser, JsonMemory, "Out of memory");
			return NULL;
		}
		v.text = text;
		return v;
	}
}

static JsonValue* json_parse_string_value(JsonParser* parser) {
	char[..] buffer = {
		0
	};

	if (!json_parse_string_into(parser, &buffer)) {
		return NULL;
	}
	JsonValue* v = json_mint(parser.p, JsonString);
	if (v == NULL) {
		json_fail(parser, JsonMemory, "Out of memory");
		return NULL;
	}
	v.text = buffer;
	return v;
}

static JsonValue* json_parse_object(JsonParser* parser) {
	JsonValue* object = json_mint(parser.p, JsonObject);

	if (object == NULL) {
		json_fail(parser, JsonMemory, "Out of memory");
		return NULL;
	}
	if (parser.depth >= JsonMaxDepth) {
		json_fail(parser, JsonLimit, "JSON nesting too deep");
		return NULL;
	}
	parser.depth++;
	if (!json_expect(parser, '{', "Expected '{'")) {
		parser.depth--;
		return NULL;
	}
	json_skip_ws(parser);
	if (json_peek(parser) == '}') {
		(void)json_take(parser, NULL);
		parser.depth--;
		return object;
	}
	for (;;) {
		char[..] key = {
			0
		};
		JsonValue* value = NULL;

		if (!json_parse_string_into(parser, &key)) {
			parser.depth--;
			return NULL;
		}
		json_skip_ws(parser);
		if (!json_expect(parser, ':', "Expected ':' after object key")) {
			parser.depth--;
			return NULL;
		}
		value = json_parse_value(parser);
		if (value == NULL) {
			parser.depth--;
			return NULL;
		}
		{
			JsonEntry* existing = json_object_find(object, key);
			if (existing != NULL) {
				existing.value = value;
			} else {
				JsonEntry entry = {
					0
				};
				entry.key = key;
				entry.value = value;
				if (!parser.p.push(&object.entries, entry)) {
					json_fail(parser, JsonMemory, "Out of memory");
					parser.depth--;
					return NULL;
				}
			}
		}
		json_skip_ws(parser);
		if (json_peek(parser) == '}') {
			(void)json_take(parser, NULL);
			parser.depth--;
			return object;
		}
		if (!json_expect(parser, ',', "Expected ',' or '}' after object value")) {
			parser.depth--;
			return NULL;
		}
		json_skip_ws(parser);
	}
}

static JsonValue* json_parse_array(JsonParser* parser) {
	JsonValue* array = json_mint(parser.p, JsonArray);

	if (array == NULL) {
		json_fail(parser, JsonMemory, "Out of memory");
		return NULL;
	}
	if (parser.depth >= JsonMaxDepth) {
		json_fail(parser, JsonLimit, "JSON nesting too deep");
		return NULL;
	}
	parser.depth++;
	if (!json_expect(parser, '[', "Expected '['")) {
		parser.depth--;
		return NULL;
	}
	json_skip_ws(parser);
	if (json_peek(parser) == ']') {
		(void)json_take(parser, NULL);
		parser.depth--;
		return array;
	}
	for (;;) {
		JsonValue* item = json_parse_value(parser);
		if (item == NULL) {
			parser.depth--;
			return NULL;
		}
		if (!parser.p.push(&array.items, item)) {
			json_fail(parser, JsonMemory, "Out of memory");
			parser.depth--;
			return NULL;
		}
		json_skip_ws(parser);
		if (json_peek(parser) == ']') {
			(void)json_take(parser, NULL);
			parser.depth--;
			return array;
		}
		if (!json_expect(parser, ',', "Expected ',' or ']' after array value")) {
			parser.depth--;
			return NULL;
		}
		json_skip_ws(parser);
	}
}

static JsonValue* json_parse_value(JsonParser* parser) {
	json_skip_ws(parser);
	char c = json_peek(parser);
	switch (c) {
	case '{':
		return json_parse_object(parser);
	case '[':
		return json_parse_array(parser);
	case '"':
		return json_parse_string_value(parser);
	case 't': {
		if (!json_consume_literal(parser, "true")) {
			return NULL;
		}
		JsonValue* v = json_bool(parser.p, true);
		if (v == NULL) {
			json_fail(parser, JsonMemory, "Out of memory");
		}
		return v;
	}
	case 'f': {
		if (!json_consume_literal(parser, "false")) {
			return NULL;
		}
		JsonValue* v = json_bool(parser.p, false);
		if (v == NULL) {
			json_fail(parser, JsonMemory, "Out of memory");
		}
		return v;
	}
	case 'n': {
		if (!json_consume_literal(parser, "null")) {
			return NULL;
		}
		JsonValue* v = json_null(parser.p);
		if (v == NULL) {
			json_fail(parser, JsonMemory, "Out of memory");
		}
		return v;
	}
	case 0:
		json_fail(parser, JsonInvalid, "Expected JSON value");
		return NULL;
	default:
		if (c == '-' || json_digit(c)) {
			return json_parse_number_value(parser);
		}
		break;
	}
	json_fail(parser, JsonInvalid, "Invalid JSON value");
	return NULL;
}

// Parse one JSON value. On failure value is NULL and error describes the first fault.
(JsonValue*, JsonError) json_parse([[region]] Pool* p, const char[..] text) {
	JsonParser parser = {
		0
	};

	if (p == NULL) {
		return (NULL, json_error(JsonInvalid, 1, 1, "null pool"));
	}
	parser.p = p;
	parser.cursor = ptr(text);
	parser.end = ptr(text) + len(text);
	parser.line = 1;
	parser.column = 1;
	parser.error = json_ok();
	JsonValue* value = json_parse_value(&parser);
	if (value == NULL) {
		if (parser.error.code == JsonOk) {
			json_fail(&parser, JsonInvalid, "Invalid JSON");
		}
		return (NULL, parser.error);
	}
	json_skip_ws(&parser);
	if (parser.cursor < parser.end) {
		json_fail(&parser, JsonInvalid, "Trailing data after JSON value");
		return (NULL, parser.error);
	}
	return (value, json_ok());
}
