@dynamicMemberLookup
final class Store {
    var person = Person()
    subscript<Part>(dynamicMember path: WritableKeyPath<Person, Part>) -> Part {
        get { print("get"); return person[keyPath: path] }
        set { print("set"); person[keyPath: path] = newValue }
    }
    subscript<Part>(dynamicMember path: KeyPath<Person, Part>) -> String { "read only: \(person[keyPath: path])" }
}

func useStore() {
    let store = Store()
    store.name = "Bob"
    store.name += "by"
    store.address.numbers[1] = 9
    let maybe: Store? = store
    print(maybe?.name as Any, store.address.numbers)
}
