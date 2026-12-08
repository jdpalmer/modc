/* json package: parse, lossless numbers, escapes, stringify. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <json>
#include <str>

int test_roundtrip_object() {
	pool p {
		const char[..] src =
			"{\"fill-column\":100,\"theme-mode\":1,\"keybindings\":{\"C-l\":null}}";
		auto (v, err) = json_parse(&p, src);
		assert(err.code == JsonOk);
		assert(v != NULL && v.kind() == JsonObject);
		auto (fc, found) = v.get("fill-column");
		assert(found);
		auto (n, ok) = fc.as_i64();
		assert(ok && n == 100);
		auto (kb, kb_found) = v.get("keybindings");
		assert(kb_found && kb.kind() == JsonObject);
		auto (out, serr) = v.stringify(&p);
		assert(serr.code == JsonOk);
		auto (found_key, _) = out.find("fill-column");
		assert(found_key);
	}
	return 0;
}

int test_lossless_number() {
	pool p {
		auto (v, err) = json_parse(&p, "9007199254740993");
		assert(err.code == JsonOk);
		auto (text, ok) = v.as_number();
		assert(ok && text.eq("9007199254740993"));
		auto (n, iok) = v.as_i64();
		assert(iok && n == 9007199254740993L);
		auto (out, serr) = v.stringify(&p);
		assert(serr.code == JsonOk && out.eq("9007199254740993"));
	}
	return 0;
}

int test_bad_trailing() {
	pool p {
		auto (v, err) = json_parse(&p, "true false");
		assert(v == NULL && err.code == JsonInvalid);
		assert(len(err.message) != 0);
	}
	return 0;
}

int test_escape_unicode() {
	pool p {
		auto (v, err) = json_parse(&p, "\"\\u00e9\"");
		assert(err.code == JsonOk);
		auto (s, ok) = v.as_string();
		assert(ok && len(s) == 2);
		assert((s[0] & 0xFF) == 0xC3 && (s[1] & 0xFF) == 0xA9);
	}
	return 0;
}

int test_array_and_build() {
	pool p {
		JsonValue* arr = json_array(&p);
		assert(arr.push(&p, json_bool(&p, true)));
		assert(arr.push(&p, json_string(&p, "x")));
		assert(arr.len() == 2);
		assert(arr.at(0).kind() == JsonBool);
		auto (out, err) = arr.stringify(&p);
		assert(err.code == JsonOk && out.eq("[true,\"x\"]"));

		JsonValue* obj = json_object(&p);
		assert(obj.set(&p, "a", json_number(&p, "1")));
		assert(obj.set(&p, "a", json_number(&p, "2")));
		auto (a, found) = obj.get("a");
		assert(found);
		auto (text, ok) = a.as_number();
		assert(ok && text.eq("2"));
	}
	return 0;
}

int test_truncated_object() {
	pool p {
		const char[..] good = "{\"menu\":{\"id\":\"file\",\"value\":\"File\"}}";
		const char[..] bad = "{\"a\":1";
		auto (v, err) = json_parse(&p, good);
		assert(err.code == JsonOk && v != NULL);
		auto (v2, err2) = json_parse(&p, bad);
		assert(v2 == NULL && err2.code == JsonInvalid);
	}
	return 0;
}

int main() {
	assert(test_roundtrip_object() == 0);
	assert(test_lossless_number() == 0);
	assert(test_bad_trailing() == 0);
	assert(test_escape_unicode() == 0);
	assert(test_array_and_build() == 0);
	assert(test_truncated_object() == 0);
	return 0;
}
