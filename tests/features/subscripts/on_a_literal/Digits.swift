extension Int { subscript(bit n: Int) -> Int { (self >> n) & 1 } }
extension Double { subscript(digit n: Int) -> Int { Int(self) / n } }
extension Bool { subscript(n: Int) -> Int { self ? n : 0 } }
extension String { subscript(at i: Int) -> Character { self[index(startIndex, offsetBy: i)] } }

func numbers() -> [Int] { [5[bit: 0], 5[bit: 1], 5[bit: 2] + 1, 12.0[digit: 3], (-8.0)[digit: 2], true[4]] }
func letter() -> Character { "hello"[at: 1] }
