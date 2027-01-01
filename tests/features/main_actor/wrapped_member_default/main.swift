@propertyWrapper
struct Field<Value: Sendable> {
    var wrappedValue: Value
}

@MainActor final class Item {
    static var shared = Item()
    var count = 42
}

@MainActor
struct Entry {
    @Field var item: Item = Item.shared
    func read() -> Int { item.count }
}

@MainActor
struct FreeDefault {
    @Field var number: Int = 21 + 21
}

nonisolated func construct() -> FreeDefault {
    let make: (Int) -> FreeDefault = FreeDefault.init(number:)
    return make(9)
}

@MainActor
func check() {
    let make: @MainActor (Item) -> Entry = Entry.init(item:)
    print(Entry().read(), make(Item()).read(), construct().number)
}

await check()
