"""The Python side of the native-boundary fixture."""
import fastmath


def double(x):
    return x * 2


def run():
    fastmath.scale([1.0, 2.0, 3.0], 2.0)
    fastmath.apply(double, 5)
    fastmath.apply(double, 6)


run()
