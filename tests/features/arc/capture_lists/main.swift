let pair = counters()
print(pair.0(), pair.1())
var meter: Meter? = Meter(name: "gas", value: 5)
let read = meter?.weakReader() ?? { "none" }
let old = meter?.snapshot() ?? { "none" }
var add = meter?.unownedAdder()
print(read(), add?(50) ?? -1, read())
meter?.name = "power"
print(read(), old())
var held: (() -> Int)? = meter.map { keepAlive($0) }
meter = nil
print(read(), held?() ?? -1, add?(3) ?? -1)
add = nil
print("dropping")
held = nil
print(read(), old())
