class Base {
    let seed: Int
    init(_ seed: Int) { self.seed = seed }
}

protocol Holder: AnyObject {
    associatedtype Item
}

extension Holder where Self: Base {
    static func callback(_ value: Any) -> ((Item, Self) -> Int)? {
        value as? ((Item, Self) -> Int)
    }
}

final class Number: Base, Holder {
    typealias Item = Int
}

let combine: (Int, Number) -> Int = { value, number in value + number.seed }
let handler = Number.callback(combine)
print(handler?(2, Number(40)) ?? -1)
print(Number.callback("invalid") == nil)
