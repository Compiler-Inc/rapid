struct Box<T> {
    var items: [T]
    func pick(_ i: Int) -> T {
        items[i]
    }
}
final class Worker {
    var box = Box(items: [1, 2, 3])
    var none: String? = nil
    var twice: Int {
        get { box.items.count * 2 }
        set {
            precondition(newValue > 0, "too small")
            box.items = []
        }
    }
    func run(_ kind: Int) -> Int {
        let action: (Int) -> Int = { k in
            self.step(k)
        }
        let r = action(kind)
        return r + 1
    }
    func step(_ kind: Int) -> Int {
        switch kind {
        case 1:
            let big = Int.max - box.items.count
            let sum = big + box.items.count * 2
            return sum
        case 2:
            return none!.count
        case 3:
            return box.pick(7)
        case 4:
            fatalError("told to stop")
        case 5:
            precondition(box.items.isEmpty, "not empty")
            return 0
        case 6:
            twice = -1
            return 0
        case 7:
            return box.items.map { $0 / ($0 - 2) }.count
        case 8:
            return try! failing()
        case 9:
            defer { box.items = [] }
            return Int(Int8(box.items.count * 100))
        default:
            let v: Any = "text"
            return v as! Int
        }
    }
    func failing() throws -> Int {
        throw CancellationError()
    }
}
func crash(_ kind: Int) -> Int {
    let w = Worker()
    let r = w.run(kind)
    return r * 2
}
print(crash(Int(CommandLine.arguments[1])!))
