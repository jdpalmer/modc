/* run: 0 — label after goto/return clears fallen; continue in switch runs loop defers. */
int g;

void mark() {
	g++;
}

int defer_after_label() {
	int err = 1;
	g = 0;
	{
		defer mark();
		if (err) {
			goto out;
		}
		return 0;
	out:
		;
	}
	return g == 1 ? 0 : 1;
}

int continue_in_switch() {
	int i = 0;
	g = 0;
	for (; i < 3; i++) {
		defer mark();
		switch (i) {
		case 0:
			continue;
		case 1:
			break;
		}
	}
	return g == 3 ? 0 : 1;
}

int main() {
	if (defer_after_label() != 0) {
		return 1;
	}
	if (continue_in_switch() != 0) {
		return 2;
	}
	return 0;
}
