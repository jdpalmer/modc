// ok:
// An enumerator at INT64_MAX must not overflow when the parser advances
// the next auto value, and a short inclusive case range ending there must
// expand without signed overflow.

#include <stdint.h>

enum Edge : int64_t {
	Near = 9223372036854775806L,
	Max = 9223372036854775807L
};

int pick(Edge e) {
	switch (e) {
	case Near .. Max:
		return 1;
	}
}

int main() {
	return pick(Max);
}
