/// The type written in `if let x: T = e` says what e is asked for: a T?.
struct Snapshot<Value> { var value: Value }
struct Store {
    func load<Value>(_ key: String) -> Snapshot<Value>? { key == "none" ? nil : Snapshot(value: 7 as! Value) }
    func number<Value>(_ index: Int) -> Value? { index as? Value }
}
struct Person { var name: String }
struct Profile { var person: Person }

func guarded(_ store: Store) -> Int {
    guard let found: Snapshot<Int> = store.load("one") else { return 0 }
    return found.value
}
func missing(_ store: Store) -> Int {
    if let found: Snapshot<Int> = store.load("none") { return found.value }
    return -1
}
func chained(_ profiles: [Int: Profile]) -> String {
    if let person: Person = profiles[1]?.person { return person.name }
    return "none"
}
func repeated(_ store: Store) -> Int {
    var next = 0
    while next < 3, let number: Int = store.number(next) { next = number + 1 }
    return next
}
