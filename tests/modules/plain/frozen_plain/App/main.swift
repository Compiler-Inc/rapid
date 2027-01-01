import Lib
func go() {
  var p = P(x: 2, y: 1.5); p.x += 1
  print(p.sum(), p == P(x: 3, y: 1.5))
  for d in Dir.allCases { print(d, d.rawValue) }
  var o = Open(); o.a += 4; o.b += "!"; print(o.a, o.b, twice(o.a))
}
go()
