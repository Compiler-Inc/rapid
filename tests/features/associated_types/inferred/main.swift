print(runAll(Doubler(), [3, -8, 101]))
for line in slipLines(["bread", "a dozen speckled eggs"], code: 19) {
    print(line)
}
print(slipLines(["milk"], code: -2))
print(runAll(Doubler(), []).isEmpty, Stamper(code: 6).run("x").code)
