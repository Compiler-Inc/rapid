// Language mode 5: the variables of a script that waits belong to the main actor too.
// script
// flags: -swift-version 5
func later() async -> Int { 41 }
struct Steps: AsyncSequence, AsyncIteratorProtocol {
    mutating func next() async -> Int? { nil }
    func makeAsyncIterator() -> Steps { self }
}
var total = 1
let k = 5
nonisolated func reads() async -> Int { await total + k }
@MainActor func onMain() -> Int { total }
func plain() -> Int { k }
struct S { func m() async -> Int { await total } }
let f = { total }
for await x in Steps() { total += x }
total = f() + plain() + onMain()
