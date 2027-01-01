print(multiplier(9)(8), compose(multiplier(2), multiplier(5))(-3))
for name in ["scale", "shift", "both", "other"] {
    print(name, pipeline(name)?(12) ?? -999)
}
print(curriedLine("row")(2.5)(true))
let partial = curriedLine("cell")(-0.125)
print(partial(false), partial(true))
print(repeated(5, multiplier(3))(2), repeated(0, multiplier(3))(2))
let grow = repeated(3) { $0 * 2 + 1 }
print(grow(4), grow(-1))
