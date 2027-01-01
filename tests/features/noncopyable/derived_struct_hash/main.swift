struct Count: ~Copyable, Hashable {
    let value: Int
}
func run() {
    let a = Count(value: 9)
    let b = Count(value: 9)
    let c = Count(value: 10)
    print(a == b, b == c, a.hashValue == b.hashValue)
}
run()
struct Packet<Value: ~Copyable>: ~Copyable {
    let value: Value
}
extension Packet: Copyable where Value: Copyable {}
extension Packet: Equatable where Value: Equatable {}
extension Packet: Hashable where Value: Hashable {}
let x = Packet(value: 21)
let y = Packet(value: 21)
print(x == y, x.hashValue == y.hashValue)
