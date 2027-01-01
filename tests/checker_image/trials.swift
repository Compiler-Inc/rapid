struct A: Equatable { var n = 1 }
let a = A(), b = A()
let r1 = [a] == [b]
let r2 = [a] != [b]
let r3 = Optional(a) != Optional(b)
let r4 = ["z"] == ["y"]
let r5 = [0.0] == [-0.0]
let r6 = Array("a".utf8) == Array("b".utf8)
func j(_ a: some Sequence<Int>, _ b: some Sequence<Int>) -> [Int] { Array(a) + Array(b) }
let r7 = [1, 2].map { ($0, 1) < ($0, 2) }
let r8 = (1, "a") < (2, "b")
var it = [1].makeIterator()
let r9 = it.next() != nil
