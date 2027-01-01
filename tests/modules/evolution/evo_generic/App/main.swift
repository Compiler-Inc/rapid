import Lib
func same<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func go() { var b = Box(3); b.item += 1; let c = b.map { "\($0)s" }; print(b.item, c.item, same(b, Box(4)), same(c, Box("x")))
  let s = some(); print(s.count, Array(s)) }
go()
