struct Slot<T> { var value: T }
struct Rule<each Input> {
    private let test: (repeat Slot<each Input>) -> Bool
    init(_ test: @escaping (repeat Slot<each Input>) -> Bool) { self.test = test }
    func holds(_ slot: repeat Slot<each Input>) -> Bool { test(repeat each slot) }
}
/* The pack of a type written without arguments comes from the context. */
func positive() -> Rule<Int> { Rule { $0.value > 0 } }
func longer() -> Rule<String, Int> { Rule({ $0.value.count > $1.value }) }
