let steps = twice { $0 * 3 }
print(steps[0](2), steps[1](2), composed(steps)(1))
let table = named({ "one" }, { "two" })
print(table["f"]?() ?? "-", table["g"]?() ?? "-", table["h"] == nil)
for f in sendable({ print("sent", $0) }) { f("x") }
