protocol Buildable { init(_ n: Int) }
typealias Requirement = Buildable
struct Factory<Buildable: Requirement> {
    func make() -> Buildable { Buildable(12) }
}
struct Item: Buildable {
    let value: Int
    init(_ n: Int) { value = n }
}
print(Factory<Item>().make().value)
