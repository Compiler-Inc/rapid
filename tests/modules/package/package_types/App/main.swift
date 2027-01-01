import Lib
struct Holder { var before = 1; var p: Pk; var after = 2 }
func go() { var h = Holder(p: Pk(a: 4)); h.p.a += 1; h.after += 1; print(h.before, h.p.a, h.p.s, h.after, Fz(a: 3).a, glob, C().v) }
go()
