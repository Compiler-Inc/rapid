protocol Readable { static func read() -> Self }
extension Bool: Readable { static func read() -> Self { false } }
struct Bank {
    subscript(_ i: Int) -> (any Readable)? { nil }
    subscript<T: Readable>(_ i: Int) -> T { T.read() }
    func get() -> Int? { 1 }
    func get<T: Readable>() -> T? { T.read() }
}
func flag(_ bank: Bank) -> Bool { !bank[1] }
func forced(_ bank: Bank) -> Bool { !bank.get()! }
print(flag(Bank()), forced(Bank()))
