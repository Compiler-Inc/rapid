import Lib
struct Holder { var before = 1; var o: Open; var after = 2 }
func go() {
  var o = Open(a: 1, b: "x"); o.a += 10; o.b += "y"; o.bump()
  print(o.show(), o.a, o.b)
  var h = Holder(o: o); h.o.a = 5; h.after += 1; let k = h
  print(k.before, k.o.show(), k.after); Open.count += 1; print(Open.count)
  let f = Fixed(x: 4, o: true); print(f.x, f.o)
  let list = [o, k.o]; print(list.map { $0.a })
}
go()
