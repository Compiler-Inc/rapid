func identity<T>(_ x: T) -> T { x }
func identity<T>(_ x: T, _ y: T) -> T { y }

struct Container<T> {
    let value: T
    func pick<U>(_ x: U) -> U { x }
}

func local() {
    func Container<T>(_ x: T) -> T { x }
    let item = Container<String>(7)
    print(type(of: item), item)
}

let inferred = identity<Double>(2)
let contextual: Double = identity<Int>(3)
print(type(of: inferred), inferred)
print(type(of: contextual), contextual)
let box = Container<Double>(value: 4)
let element = box.pick<Float>(5)
print(type(of: box.value), box.value, type(of: element), element)
print(identity<String>(1, 6))
local()

struct Payload {
    let kind: String
    init<T>(_ value: T) { kind = String(describing: T.self) }
}

func apply(_ f: (Int) -> Int) -> Int { f(11) }
let transform: (Int) -> Int = identity<Double>
let method: ((Int) -> Int)? = box.pick<String>
let make: (Int) -> Payload = Payload.init<Double>
let direct = Payload.init<String>(10)
print(transform(8), method!(9), apply(identity<Double>))
print(direct.kind, make(12).kind)
