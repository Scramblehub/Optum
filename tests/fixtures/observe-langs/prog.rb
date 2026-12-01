class Op
  def apply(x) = raise NotImplementedError
end

class Twice < Op
  def apply(x) = twice(x)
  def twice(x) = 2 * x
end

def inner(i) = i + 1

def helper(n)
  s = 0
  n.times { |i| s += inner(i) }   # a block: its calls are helper's
  s
end

def apply(op, x) = op.apply(x)

def fact(n) = n <= 1 ? 1 : n * fact(n - 1)

def run = helper(3) + apply(Twice.new, 4) + fact(3)

puts run
