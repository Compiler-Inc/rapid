print(less(-1, 1), less(1, -1), less(-128, 127), atLeast(200, 100), atLeast(100, 200), atLeast(5, 5))
print(more(UInt64.max, 1), more(1, UInt64.max), atMost(UInt.max, 0), atMost(0, UInt.max))
print(same(-1, -1), same(-1, 1), isLow(9), isLow(4_000_000_000))
