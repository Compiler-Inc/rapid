struct Reader {
    var count = 0
    let enabled: Bool

    var flag: Bool {
        mutating get {
            count += 1
            return enabled
        }
    }

    mutating func check(_ take: Bool) -> Int {
        lazy var flag = flag
        if take && flag {
            return count + (flag ? 10 : 0)
        }
        return count
    }
}

var r1 = Reader(enabled: true)
print(r1.check(true), r1.count)
var r2 = Reader(enabled: false)
print(r2.check(false), r2.count)
