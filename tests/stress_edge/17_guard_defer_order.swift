var log: [String] = []

enum E: Error { case boom }

func fNormal(_ x: Int) -> Int {
    defer { log.append("n_outer1") }
    defer { log.append("n_outer2") }
    guard x > 0 else {
        log.append("n_guard")
        return -1
    }
    do {
        defer { log.append("n_inner") }
        log.append("n_body")
    }
    return x
}

func fLoop() {
    for i in 0..<4 {
        defer { log.append("l\(i)_d") }
        if i == 1 { log.append("l1_cont"); continue }
        if i == 3 { log.append("l3_brk"); break }
        log.append("l\(i)_ok")
    }
}

func fThrow(_ shouldThrow: Bool) throws {
    defer { log.append("t_outer") }
    if shouldThrow {
        defer { log.append("t_inner") }
        log.append("t_before")
        throw E.boom
    }
    log.append("t_ok")
}

let r1 = fNormal(0)
let r2 = fNormal(5)
fLoop()
do { try fThrow(true) } catch { log.append("caught") }
do { try fThrow(false) } catch { log.append("caught2") }

print("r:\(r1),\(r2)")
print("log:\(log.joined(separator: ","))")
