let spring = ["tea": 2.5, "rice": 4.0, "salt": 0.75]
let autumn = ["tea": 3.25, "rice": 3.5, "figs": 9.0]
print(text(raised(spring, by: 1)))
print(text(combined(spring, autumn)))
print(text(expensive(combined(spring, autumn))))
print(combined(spring, [:]) == spring, spring == autumn)
var items = layout(["jam", "oil", "soap", "wax", "string"])
print(lines(items))
discount(&items, aisle: 1)
print(lines(items))
let pairs = Dictionary(uniqueKeysWithValues: zip(["x", "y"], [1.5, -2.0]))
print(text(pairs))
