import Lib
func go() { print(limit)
  var r = R(); let w: WritableKeyPath<R, Int> = \.a; r[keyPath: w] = 5; r[3] = 20; let ks: [KeyPath<R, Int>] = [\.a, \.b, \.c, \.[1]]
  print(ks.map { r[keyPath: $0] }, R.zero.a, \R.a == \R.a) }
go()
