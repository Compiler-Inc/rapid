print(countdown(from: 100))
print(verdict(77), verdict(-4))
print(numbersAbove(8, in: [3, 9, 27, 8, -9, 81]))
print(combine(2.25, -4) { $0 * Double($1) })
times(3) { print("step", $0) }
print(keep([5, 6, 7, 8]) { $0 % 2 == 0 })
print(choose(false, yes: { "a" }, no: { "b" }))
