func order(_ a: (Int, Int), _ b: (Int, Int)) -> Int {
    var bits = 0
    if a < b { bits += 1 }
    if a <= b { bits += 10 }
    if a > b { bits += 100 }
    if a >= b { bits += 1000 }
    if a == b { bits += 10000 }
    if a != b { bits += 100000 }
    return bits
}
