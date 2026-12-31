// A shared library in C++: exceptions go into it and out of it.
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
struct lib_error : std::runtime_error { int code; lib_error(int c) : std::runtime_error("from the library"), code(c) {} };
struct Shape { virtual ~Shape(); virtual double area() const = 0; static int alive; Shape() { alive++; } };
Shape::~Shape() { alive--; } int Shape::alive;
void lib_throw(int c) { std::string s = "cleaned"; struct L { ~L() { std::cout << "[library frame left] "; } } l; throw lib_error(c); }
int lib_call(const std::function<int(int)> &f, int x) { try { return f(x); } catch (const std::logic_error &e) { std::cout << "library caught: " << e.what() << '\n'; return -1; } }
