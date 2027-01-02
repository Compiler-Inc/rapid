// ~Copyable enum with noncopyable payloads and consuming switch
var events: [String] = []

struct Handle: ~Copyable {
    let n: Int
    init(_ n: Int) { self.n = n; events.append("h+\(n)") }
    consuming func close() -> Int {
        let v = n
        events.append("close:\(v)")
        discard self
        return v
    }
    deinit { events.append("h-\(n)") }
}

enum State: ~Copyable {
    case empty
    case one(Handle)
    case two(Handle, Int)
}

func drain(_ s: consuming State) -> Int {
    switch consume s {
    case .empty:
        return 0
    case .one(let h):
        return h.close()
    case .two(let h, let k):
        return h.peekOrDrop() + k
    }
}

extension Handle {
    borrowing func peekOrDrop() -> Int { n * 10 }
}

print(drain(.empty))
print(drain(.one(Handle(5))))
print(drain(.two(Handle(7), 3)))
print(events.joined(separator: ","))
