// ~Copyable struct with deinit, consuming, borrowing, inout, conditional consume
var log: [String] = []

struct Token: ~Copyable {
    var id: Int
    init(_ id: Int) {
        self.id = id
        log.append("init:\(id)")
    }
    borrowing func peek() -> Int { id }
    mutating func bump() { id += 100 }
    consuming func finish() -> Int {
        let v = id
        log.append("finish:\(v)")
        discard self
        return v
    }
    deinit {
        log.append("deinit:\(id)")
    }
}

func consumeCond(_ t: consuming Token, flag: Bool) -> Int {
    if flag {
        return t.finish()
    }
    return t.peek() * 10
}

func testNC() {
    var a = Token(1)
    a.bump()
    print("peek=\(a.peek())")
    print("c1=\(consumeCond(a, flag: true))")
    let b = Token(2)
    print("c2=\(consumeCond(b, flag: false))")
    do {
        let c = Token(3)
        if c.peek() == 3 {
            let d = Token(4)
            _ = d.finish()
        }
    }
    print(log.joined(separator: ","))
}

testNC()
