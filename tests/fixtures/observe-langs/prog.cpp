#include <cstdio>
struct Op { virtual int apply(int x) = 0; virtual ~Op() {} };
struct Twice : Op { int apply(int x) override { return twice(x); } static int twice(int x) { return 2 * x; } };
int inner(int i) { return i + 1; }
int helper(int n) { int s = 0; for (int i = 0; i < n; ++i) s += inner(i); return s; }
int apply(Op& op, int x) { return op.apply(x); }
int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
int run() { Twice t; return helper(3) + apply(t, 4) + fact(3); }
int main() { std::printf("%d\n", run()); }
