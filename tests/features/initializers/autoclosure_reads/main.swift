print(S(nil, 0), S("ab", 2), S("abcd", 4), M(1), M(5))
print(C(0).b, C(3).c, C("abc")?.n ?? -1, C("q") == nil, G(nil, "d").w, G([1], [2]).w)
do { print(try T([1, 2]), try T(nil)); print(try T([1, -2])) } catch { print(error) }
let loud = Loud(3)
loud.n = 9
print(Pair(1), Pair(2), Side(1), Side(2), Held(1).a, Held(2).a, loud.seen)
