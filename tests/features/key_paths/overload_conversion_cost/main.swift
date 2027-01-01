struct Item {
    var flag: Bool
    let enabled: Bool
}
func pick(_ path: KeyPath<Item, Bool>) -> Int { 1 }
func pick(_ test: (Item) -> Bool) -> Int { 2 }
func acceptsFunction(_ test: (Item) -> Bool) -> Bool {
    test(Item(flag: true, enabled: false))
}
print(pick(\.flag), pick(\.enabled), pick { $0.flag })
print(acceptsFunction(\.flag), acceptsFunction(\.enabled))
