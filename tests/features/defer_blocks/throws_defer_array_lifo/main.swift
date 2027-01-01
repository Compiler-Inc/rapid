enum Err: Error { case bad(Int) }

func work(_ x: Int, _ log: inout [Int]) throws -> Int {
    defer { log.append(-x) }
    log.append(x)
    if x % 3 == 0 { throw Err.bad(x) }
    defer { log.append(x * 10) }
    return (x + 43) % 1009
}

var log: [Int] = []
var acc = 0
for i in 0..<5 {
    do { acc = (acc + (try work(i + 3, &log))) % 4099 }
    catch Err.bad(let v) { acc = (acc - v) % 4099 }
    catch { acc = -999 }
}
var h = 0
for e in log { h = (h * 31 + e) % 10007 }
print("\(acc)|\(log.count)|\(h)")
