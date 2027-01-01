let curve = Polynomial(factors: [1, -2, 0.5])
print(curve(4), curve(-1))
print(curve.callAsFunction(from: -1, to: 2), curve(from: 6, to: 6))
for line in runAll(Command(name: "cut"), curve) {
    print(line)
}
print(Command(name: "stop")())
