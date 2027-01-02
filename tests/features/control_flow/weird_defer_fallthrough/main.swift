// defer + do/catch + switch fallthrough + labeled break/continue + guard case
enum Cmd {
    case a(Int)
    case b(String)
    case c
}

var trace: [String] = []

func process(_ cmd: Cmd) -> Int {
    defer { trace.append("exit") }
    switch cmd {
    case .a(let n) where n > 5:
        defer { trace.append("case-a-big") }
        trace.append("big:\(n)")
        fallthrough
    case .a:
        trace.append("case-a")
        return 10
    case .b(let s):
        guard s.count > 1 else {
            trace.append("short")
            return -1
        }
        trace.append("str:\(s)")
        return s.count
    case .c:
        return 0
    }
}

func loopMatrix() -> Int {
    var acc = 0
    outer: for i in 0..<5 {
        defer { trace.append("row\(i)") }
        inner: for j in 0..<5 {
            if i == 1 && j == 2 { continue outer }
            if i == 3 && j == 1 { break outer }
            if j % 2 == 0 { continue inner }
            acc += i * 10 + j
        }
    }
    return acc
}

print(process(.a(8)), process(.a(2)), process(.b("x")), process(.b("xyz")), process(.c))
print("mat=\(loopMatrix())")
var seq: [Cmd] = [.a(1), .a(2), .c]
var idx = 0
while idx < seq.count, case .a(let v) = seq[idx] {
    trace.append("w\(v)")
    idx += 1
}
print(trace.joined(separator: ","))
