let a = Place(name: "a", kind: .small), b = Place(name: "a", kind: .large)
print(a == b, a == a, Set([a, b, a]).count, Kind.allCases.count, Kind(rawValue: "large") == .large)
print(twice(Screen().width), Screen() == Screen())
