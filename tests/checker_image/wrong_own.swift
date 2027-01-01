func + (a: Int, b: Int) -> Int { return a - b }
let k = 5
let x01 = k + 1
let x02 = 1 + 2
let x03 = k * 2 + 1
let x04 = k * 2 - 1

final class Bucket {
    var value = 0
    static func += (lhs: Bucket, rhs: Int) { lhs.value = rhs }
    static func += (lhs: inout Bucket, rhs: Bucket) { lhs = rhs }
}

func update(_ item: Bucket) {
    item += 2
    item += Bucket()
    let count = 0
    count += 1
}
