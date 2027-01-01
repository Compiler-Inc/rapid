final class Lamp {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { print("\(name) off") }
}

struct Pair {
    var left: Lamp?
    var word: String?
}

protocol Shape { var sides: Int { get } }
struct Square: Shape { let sides = 4 }

enum Signal { case red, green(Int) }

func isMissing(_ lamp: Lamp?) -> Bool { lamp == nil }
func isThere(_ lamp: Lamp?) -> Bool { nil != lamp }
func hasNoRule(_ rule: ((Int) -> Bool)?) -> Bool { rule == nil }
func hasNoShape(_ shape: (any Shape)?) -> Bool { shape == nil }
func hasNoValue<T>(_ value: T?) -> Bool { value == nil }
func hasNoSignal(_ signal: Signal?) -> Bool { nil == signal }

extension Pair {
    var isEmpty: Bool { left == nil && word == nil }

    mutating func drain() -> Bool {
        let had = left != nil
        left = nil
        return had && left == nil
    }
}

func made(_ name: String?) -> Lamp? { name.map { Lamp($0) } }

func countMissing(_ lamps: [Lamp?]) -> Int {
    var missing = 0
    for lamp in lamps where lamp == nil { missing += 1 }
    return missing
}

func compareFresh() {
    print("before", made("hall") == nil, "after")
    print("before", made(nil) != nil, "after")
}
