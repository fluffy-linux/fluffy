#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
struct lib_error : std::runtime_error { int code; lib_error(int); };
struct Shape { virtual ~Shape(); virtual double area() const = 0; static int alive; Shape() { alive++; } };
struct Circle : Shape { double r; Circle(double r) : r(r) {} double area() const override { return 3.14159 * r * r; } };
void lib_throw(int); int lib_call(const std::function<int(int)> &, int);
template <class... A> long total(A... a) { return (0L + ... + a); }
static thread_local std::string name = "main's";
extern "C" int by_c(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int main()
{
	try { lib_throw(5); } catch (const std::runtime_error &e) { auto l = dynamic_cast<const lib_error *>(&e); std::cout << e.what() << ' ' << (l ? l->code : -1) << '\n'; }
	std::cout << lib_call([](int x) -> int { throw std::invalid_argument("from the program " + std::to_string(x)); }, 3) << ' ' << lib_call([](int x) { return x * 2; }, 21) << '\n';
	{ std::vector<std::unique_ptr<Shape>> v; for (int i = 1; i < 4; i++) v.push_back(std::make_unique<Circle>(i)); double s = 0; for (auto &x : v) s += x->area(); std::cout << std::fixed << std::setprecision(2) << s << ", alive " << Shape::alive; } std::cout << " then " << Shape::alive << '\n';
	std::atomic<int> n{0}; std::mutex m; std::vector<std::string> names; { std::vector<std::thread> t; for (int i = 0; i < 4; i++) t.emplace_back([&, i] { name = "thread " + std::to_string(i); for (int k = 0; k < 5000; k++) n++; std::lock_guard<std::mutex> g(m); names.push_back(name); }); for (auto &x : t) x.join(); }
	std::sort(names.begin(), names.end()); std::cout << n << ' ' << names.size() << ' ' << names[3] << ", " << name << '\n';
	auto f = std::async(std::launch::async, [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); if (name.size()) throw std::out_of_range("through a future"); return 1; }); try { f.get(); } catch (const std::exception &e) { std::cout << "caught " << e.what() << '\n'; }
	std::regex re("(\\w+)@(\\w+)\\.so"); std::smatch q; std::string s = "write to root@fluffy.so now"; if (std::regex_search(s, q, re)) std::cout << "regex: " << q[1] << " at " << q[2] << '\n';
	{ std::ofstream o("t.txt"); o << 12.5 << ' ' << std::hex << 255 << ' ' << "word"; } std::ifstream i("t.txt"); double d; std::string h, w; i >> d >> h >> w; std::cout << "file: " << d << ' ' << h << ' ' << w << '\n';
	std::istringstream is("3.25 -7 x"); double a; int b; char c; is >> a >> b >> c; long double l = 1; for (int k = 1; k < 20; k++) l *= k + 0.5L; std::cout << "read: " << a << ' ' << b << ' ' << c << ", long double " << std::setprecision(6) << l << '\n';
	std::cout << "twenty arguments: " << total(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20) << '\n';
	try { throw 42; } catch (int x) { std::cout << "int " << x << '\n'; } std::cout << "done" << std::endl; return 3;
}
