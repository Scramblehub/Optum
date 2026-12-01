package main
import "fmt"
type Op interface{ Apply(x int) int }
type Twice struct{}
func (Twice) Apply(x int) int { return twice(x) }
func twice(x int) int { return 2 * x }
func inner(i int) int { return i + 1 }
func helper(n int) int { s := 0; for i := 0; i < n; i++ { s += inner(i) }; return s }
func apply(op Op, x int) int { return op.Apply(x) }
func fact(n int) int { if n <= 1 { return 1 }; return n * fact(n-1) }
func run() int { return helper(3) + apply(Twice{}, 4) + fact(3) }
func main() { fmt.Println(run()) }
