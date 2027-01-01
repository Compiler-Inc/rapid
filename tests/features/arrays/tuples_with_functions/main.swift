let center = Center()
let first = center.on("open") { $0.count }
let second = center.on("open") { text in print("second sees \(text)"); return -1 }
print(first, second, center.fire("open", "door"), center.fire("shut", "door"))
center.off("open", first)
print(center.fire("open", "window"))
center.replace("open") { _ in 42 }
print(center.fire("open", ""))
for (name, step) in steps(3) { print(name, step(10)) }
