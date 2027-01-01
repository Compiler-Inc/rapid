func opened<O: Opening>(_ o: O) -> Int { return o.open().value() }
print(opened(Fixed(kept: "x")), ByName<String>.T.self, Named<Bool>.T.self, Unnamed<Bool>.T.self)
print(Grade(rawValue: 5) == .high, Grade(rawValue: 2) == nil, Grade.low.rawValue, Grade.RawValue.self)
print(Maker().make(), Maker().read(7), Maker.Token.self)
var walk = Outer(items: ["a", "b"]).walk()
while let s = walk.next() { print(s) }
var back = Outer(items: ["a", "b"]).back()
print(back.isLast("a", ==))
while let s = back.next() { print(s) }
print(workIsShared())
