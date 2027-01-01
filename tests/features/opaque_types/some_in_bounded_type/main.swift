let cat = Box(value: Cat()), rex = Box(value: Dog(name: "rex"))
print(name(cat), name(rex))
print(names(cat, rex, with: Dog(name: "ace")), mixed(Dog(name: "old"), cat, rex))
print(many([rex, rex], or: Leaf(Cat())), many([cat], or: Leaf<Dog>?.none))
print(pair(Two(shelf: Row(items: [Dog(name: "a"), Dog(name: "b")]), one: Dog(name: "c"))), called { rex }, keys([1, 2, 1]))
var counter = Counter(cat)
counter.add(Leaf(Dog(name: "max")), times: 2)
print(counter.log, counter[cat], counter[rex])
print(cat.same(rex), rex.same(Box(value: Dog(name: "rex"))), cat.both(7, Leaf(Dog(name: "z"))))
var changing = rex
change(&changing) { print("saw", $0) }
