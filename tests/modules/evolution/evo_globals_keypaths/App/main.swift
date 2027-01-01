import Lib
func go() { level += limit; print(level, limit)
  var r = R(); r[keyPath: \.a] = 5; r[3] = 20; let ks: [KeyPath<R, Int>] = [\.a, \.b, \.c, \.[1]]
  print(ks.map { r[keyPath: $0] }, R.zero.a, \R.a == \R.a) }
go()
