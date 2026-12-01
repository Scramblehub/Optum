trait Op { fn apply(&self, x: i32) -> i32; }
struct Twice;
impl Op for Twice { fn apply(&self, x: i32) -> i32 { twice(x) } }
fn twice(x: i32) -> i32 { 2 * x }
fn inner(i: i32) -> i32 { i + 1 }
fn helper(n: i32) -> i32 { let mut s = 0; for i in 0..n { s += inner(i); } s }
fn apply(op: &dyn Op, x: i32) -> i32 { op.apply(x) }
fn fact(n: i32) -> i32 { if n <= 1 { 1 } else { n * fact(n - 1) } }
fn run() -> i32 { helper(3) + apply(&Twice, 4) + fact(3) }
fn main() { println!("{}", run()); }
