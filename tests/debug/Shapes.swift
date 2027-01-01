struct Point {
    var x: Int
    var y: Int
    var sum: Int { x + y }
    var twice: Int {
        get { x * 2 }
        set { x = newValue / 2 }
    }
    mutating func move(by d: Int = 1) {
        x += d
        y += d
    }
    static func make(_ n: Int) -> Point {
        return Point(x: n, y: n)
    }
}
class Animal {
    let name: String
    var legs = 4
    init(name: String) {
        self.name = name
    }
    func speak() -> String {
        "I am \(name)"
    }
    deinit {
        note("gone \(name)")
    }
}
final class Dog: Animal {
    lazy var tricks: [String] = ["sit", "roll"]
    override func speak() -> String {
        let base = super.speak()
        return base + "!"
    }
}
enum Shape {
    case dot
    case circle(Int)
    case box(Int, Int)
    var area: Int {
        switch self {
        case .dot:
            return 0
        case .circle(let r):
            return 3 * r * r
        case .box(let a, let b) where a == b:
            return a * a
        case .box(let a, let b):
            return a * b
        }
    }
}
protocol Speaker { func speak() -> String }
extension Animal: Speaker {}
struct Bad: Error { var code: Int }
nonisolated(unsafe) var log: [String] = []
let table = [3, 1, 2]
func note(_ s: String) {
    log.append(s)
}
func biggest<T: Comparable>(_ items: [T]) -> T? {
    var best: T? = nil
    for item in items {
        if let b = best {
            if item > b {
                best = item
            }
        } else {
            best = item
        }
    }
    return best
}
func risky(_ n: Int) throws -> Int {
    defer { note("left risky") }
    guard n > 0 else {
        throw Bad(code: n)
    }
    return n * 2
}
func total(_ n: Int) -> Int {
    var sum = 0
    var i = 0
    while i < n {
        if i % 2 == 0 {
            sum += i
        } else {
            sum -= 1
        }
        i += 1
    }
    func add(_ k: Int) -> Int {
        return sum + k
    }
    let more = [1, 2, 3].map { v in
        v * add(v)
    }
    return more.reduce(0, +)
}
func shapes() -> String {
    var p = Point.make(4)
    p.move()
    p.twice = 20
    let d = Dog(name: "Rex")
    let s: any Speaker = d
    var out = s.speak()
    out += " \(p.sum) \(d.tricks.count) \(Shape.box(2, 3).area)"
    do {
        out += " \(try risky(3))"
        out += " \(try risky(-1))"
    } catch let e as Bad {
        out += " bad \(e.code)"
    } catch {
        out += " other"
    }
    out += " \(biggest(table) ?? 0) \(total(5))"
    return out
}
