// Included before everything else in the tests: the module's steady_clock becomes a clock
// that stands still until a test moves it
#pragma once

#include <chrono>

struct TestClock {
	typedef std::chrono::steady_clock::duration duration;
	typedef duration::rep rep;
	typedef duration::period period;
	typedef std::chrono::time_point<TestClock> time_point;
	static const bool is_steady = true;

	static duration &Time() {
		static duration time = std::chrono::hours(1);
		return time;
	}
	static time_point now() {
		return time_point(Time());
	}
};

#define steady_clock TestClock
