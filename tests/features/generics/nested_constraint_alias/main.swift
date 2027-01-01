protocol PrintValue { func put() -> Int }
protocol ReadValue { init(number: Int) }
protocol Item: PrintValue, ReadValue {}
struct Number: Item {
    var number: Int
    func put() -> Int { number }
}
struct Access {
    typealias Root = Item
    typealias Requirement = Root
    func read<T: Requirement>(_ value: T) -> Int { value.put() }
    func value(_ value: some Requirement) -> Int {
        value.put()
    }
}
let n = Number(number: 7)
print(Access().value(n), Access().read(n))
