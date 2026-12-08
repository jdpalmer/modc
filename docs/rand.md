# rand

OS-backed cryptographically secure random bytes. This is not a seedable PRNG
and not libc `rand()`.

```c
#include <rand>

uint8_t buf[32] = { 0 };
if (rand_read(ranged(buf, 32)) != RandOk) {
    return 1;
}
pool p {
    auto (token, err) = rand_bytes(&p, 16);
    if (err != RandOk) {
        return 1;
    }
}
```

## API

- `rand_read(dest)` fills an existing `uint8_t[..]` buffer.
- `rand_bytes(p, n)` allocates `n` bytes in the caller pool.

Empty reads succeed. On failure the destination contents are unspecified.

## Errors

`RandOk`, `RandInvalid` (null/oversized buffer), `RandUnavailable` (OS entropy
failed).

## Platforms

- macOS / Linux: `getentropy` (256-byte chunks).
- Windows: `BCryptGenRandom` with the system-preferred RNG (`bcrypt`).
