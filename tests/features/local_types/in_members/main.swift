var shelf = Shelf(count: 3)
shelf.label = shelf.method()
let all: [any Named] = shelf.seen + [shelf.method(), Shelf.made(at: 2, ["a", "b"]), shelf.label, shelf[4, by: 5], shelf + shelf,
                                     shelf.extended(), 21.doubled(), either(true), either(false), shown()] + rounds()
for one in all {
    print(one.name(), type(of: one))
    print(Mirror(reflecting: one).children.map { "\($0.label ?? "-")=\($0.value)" }.filter { !$0.contains("context") })
}
print(type(of: either(true)) == type(of: either(true)), type(of: either(true)) == type(of: either(false)))
