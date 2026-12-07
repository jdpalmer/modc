/* Static helpers must not be QBE `export function` (link-local). */
static int helper() {
	return 7;
}

int main() {
	return helper() == 7 ? 0 : 1;
}
