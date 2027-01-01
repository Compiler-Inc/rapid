protocol Factory {
    init()
    func count() -> Int
}
struct Item: Factory {
    func count() -> Int { 4 }
}
var factory: Factory.Type!
@MainActor func make() -> Int {
    let result = factory.init()
    return result.count()
}
factory = Item.self
print(await make())
