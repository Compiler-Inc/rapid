import Foundation

protocol Marker: ~Copyable {}
struct Box<T> where T: Marker & ~Copyable {}
struct Slot<T: Marker & ~Copyable> {}
struct Value: Encodable, Marker { let n: Int }

func boxedSize<T: Encodable & Marker>(_ value: borrowing T, _: Box<T>) throws -> Int {
    try JSONEncoder().encode(value).count
}
func slotSize<T: Encodable & Marker>(_ value: borrowing T, _: Slot<T>) throws -> Int {
    try JSONEncoder().encode(value).count
}

print(try boxedSize(Value(n: 4), Box()))
print(try slotSize(Value(n: 71), Slot()))
