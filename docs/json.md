# json

The `json` package parses and stringifies JSON into a caller-owned pool. Values
are tree-shaped (`JsonValue*`); numbers keep their **lexical form** so large
integers round-trip without floating-point loss. There is no `json_free`: reset
or leave the pool.

```c
#include <json>

pool p {
    auto (value, error) = json_parse(&p, "{\"id\":9007199254740993}");
    if (error.code != JsonOk) {
        return 1;
    }
    auto (id, found) = value.get("id");
    auto (text, ok) = id.as_number();
    // text is "9007199254740993"
    auto (out, stringify_error) = value.stringify(&p);
    if (stringify_error.code != JsonOk) {
        return 1;
    }
}
```

## Values

| `type` / `.kind()` | Payload |
| ------------------ | ------- |
| `JsonNull` | — |
| `JsonBool` | `.as_bool()` |
| `JsonNumber` | `.as_number()` lexical text; `.as_i64()` when a whole decimal fits |
| `JsonString` | `.as_string()` |
| `JsonArray` | `.len()`, `.at(i)`, `.push(p, item)` |
| `JsonObject` | `.len()`, `.get(key)`, `.entry_at(i)`, `.set(p, key, value)` |

Constructors (`json_null`, `json_bool`, `json_number`, `json_string`,
`json_array`, `json_object`) mint into the same pool.

## Errors

`JsonError.code` is one of `JsonOk`, `JsonInvalid`, `JsonMemory`, or
`JsonLimit` (nesting past `JsonMaxDepth`). `line` / `column` are 1-based for
parse faults; `message` is diagnostic.

## Limits

- Nesting depth is capped at `JsonMaxDepth` (256).
- Duplicate object keys: last write wins.
- Not provided: streaming parse, JSON Pointer/Patch, pretty-print, or
  `double` conversion (use lexical text or `.as_i64()`).
