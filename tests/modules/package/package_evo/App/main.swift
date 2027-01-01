import Lib
func go() { var p = Pk(a: 4); p.a += 1; var q = Pb(a: 2); q.a += p.f(); print(p.f(), q.a) }
go()
