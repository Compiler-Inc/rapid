import Lib
func go() throws { let t = T(v: 4); print(t.newer(), t.twice, try future(2)) }
try go()
