import Lib

func use<K, I>(_ s: Shelf<K, I>) -> String { s.words + " " + s.named(2) }
var s = Shelf(["a", "b"], as: Int.self)
s.more("c")
s.twice = 8
print(s.words, s.twice, s[1], s.same(1.5), use(s), (s as any Named).named(3))
print(Shelf([1, 2], as: String.self).sum(), [s].map(\.words), Parcel.big(1, 2, 3, 4, [5]).words, Parcel<Bool>.none.words)
