#include <cstdio>
#include <string>

#include "../../src/native/paris_zlimit.hpp"

// zlimit's rules without the game: the number syntax, the maximum per server size, 0 meaning the maximum, clamping.
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace paris_zlimit;

int main()
{
	int v = -1;
	CHECK(parse("0", v) && v == 0);
	CHECK(parse("75", v) && v == 75);
	CHECK(parse("9999", v) && v == 9999);
	CHECK(!parse("", v));
	CHECK(!parse("10000", v));
	CHECK(!parse("-5", v));
	CHECK(!parse("7 5", v));
	CHECK(!parse("5;quit", v));
	CHECK(!parse("0x10", v));

	CHECK(max_for(320) == 288);
	CHECK(max_for(264) == 232);
	CHECK(max_for(25) == 24);
	CHECK(max_for(24) == 24);
	CHECK(max_for(0) == 24);
	CHECK(max_for(28) == 24);
	CHECK(max_for(56) == 24);
	CHECK(max_for(60) == 28);

	auto r = resolve(75, 320);
	CHECK(r.value == 75 && r.max == 288 && !r.clamped);
	r = resolve(0, 320);
	CHECK(r.value == 288 && r.max == 288 && !r.clamped);
	r = resolve(400, 320);
	CHECK(r.value == 288 && r.clamped);
	r = resolve(10, 24);
	CHECK(r.value == 10 && r.max == 24);
	r = resolve(0, 24);
	CHECK(r.value == 24);
	r = resolve(30, 24);
	CHECK(r.value == 24 && r.clamped);

	std::printf(failures ? "zlimit_test FAILED\n" : "zlimit_test ok\n");
	return failures ? 1 : 0;
}
