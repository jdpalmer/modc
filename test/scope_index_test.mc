int sum(int base) {
	int result = base;
	{
		int value = 2;
		result += value;
		{
			int nested = 3;
			result += nested;
		}
		result += value;
	}
	{
		int value = 4;
		result += value;
	}
	return result;
}

int main() {
	return sum(1) != 12;
}
