func number<T: FixedWidthInteger>(_ high: Bool) throws -> T {
    high ? 31 : 17
}

func set(_ value: inout UInt32?) throws {
    value = try number(true)
}

func read<T>() -> T where T: FixedWidthInteger { 23 }
func readMaybe<T: FixedWidthInteger>() -> T? { 29 }
func genericResult<T: FixedWidthInteger>() -> T? { read() }

func select<T: FixedWidthInteger>() -> T { 5 }
func select() -> Int32? { 7 }

protocol Factory {
    static func make() -> Self
}

struct Item: Factory {
    let number: Int
    static func make() -> Item { Item(number: 11) }
}

extension Optional: Factory where Wrapped: Factory {
    static func make() -> Self { nil }
}

func create<T: Factory>() -> T { T.make() }

var slot: UInt32?
try! set(&slot)
let other: Int64? = try! number(false)
let nested: UInt16?? = read()
let maybe: UInt8?? = readMaybe()
let generic: Int? = genericResult()
let exact: Int32? = select()
let factory: Item? = create()
print(slot ?? 0, other ?? 0)
print(nested!!, maybe!!, generic ?? 0)
print(exact ?? 0, factory?.number ?? 0)
