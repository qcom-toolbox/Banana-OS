// C++ on mlibc (ports/mlibc): GNU libstdc++ over mlibc - streams, strings,
// containers, exceptions, threads, a mutex, std::function, formatting
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

static int passed, failed;
static void check(const char *what, bool ok) {
	std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
	(ok ? passed : failed)++;
}

struct Thrower {
	static int alive;
	Thrower() { alive++; }
	~Thrower() { alive--; }
};
int Thrower::alive;

int main(int argc, char **argv) {
	std::cout << "mlibc-cxx: " << argc << " argument(s), " << argv[0] << std::endl;

	std::string s = "hello";
	s += ", world";
	check("std::string", s == "hello, world" && s.find("world") == 7);

	std::vector<int> v{5, 3, 9, 1};
	std::sort(v.begin(), v.end());
	check("std::vector, std::sort", v == std::vector<int>({1, 3, 5, 9}));

	std::map<std::string, int> m{{"b", 2}, {"a", 1}};
	check("std::map", m.begin()->first == "a" && m["b"] == 2);

	std::ostringstream os;
	os << 42 << ' ' << 1.5 << ' ' << std::hex << 255;
	check("std::ostringstream", os.str() == "42 1.5 ff");

	std::istringstream is("7 8");
	int a = 0, b = 0;
	is >> a >> b;
	check("std::istringstream", a == 7 && b == 8);

	bool caught = false;
	try {
		Thrower t;
		throw std::runtime_error("boom");
	} catch (const std::exception &e) {
		caught = std::string(e.what()) == "boom" && Thrower::alive == 0;
	}
	check("throw, catch, unwinding", caught);

	auto p = std::make_shared<std::string>("shared");
	std::weak_ptr<std::string> w = p;
	p.reset();
	check("shared_ptr, weak_ptr", w.expired());

	std::function<int(int)> f = [k = 3](int x) { return x * k; };
	check("std::function, lambda", f(5) == 15);

	std::atomic<int> count{0};
	std::mutex mu;
	long total = 0;
	std::vector<std::thread> ts;
	for (int i = 0; i < 4; i++)
		ts.emplace_back([&, i] {
			for (int j = 0; j < 10000; j++) {
				count++;
				std::lock_guard<std::mutex> g(mu);
				total += i;
			}
		});
	for (auto &t : ts)
		t.join();
	check("std::thread, std::atomic, std::mutex", count == 40000 && total == 60000);

	thread_local int tl = 1;
	int other = 0;
	std::thread([&] { other = tl; tl = 5; }).join();
	check("thread_local", other == 1 && tl == 1);

	std::printf("mlibc-cxx: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
