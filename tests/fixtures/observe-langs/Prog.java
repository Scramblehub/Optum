interface Op { int apply(int x); }

class Twice implements Op {
    public int apply(int x) { return twice(x); }
    static int twice(int x) { return 2 * x; }
}

public class Prog {
    static int inner(int i) { return i + 1; }
    static int helper(int n) { int s = 0; for (int i = 0; i < n; i++) s += inner(i); return s; }
    static int apply(Op op, int x) { return op.apply(x); }
    static int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
    static int run() { return helper(3) + apply(new Twice(), 4) + fact(3); }
    public static void main(String[] args) { System.out.println(run()); }
}
