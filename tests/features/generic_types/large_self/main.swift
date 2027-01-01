var s = Shelf<Int, String>()
s.more()
s.twice = 9
print(s.words, s.twice, s[2], s.run { $0 + 1 }, s.same(1.5), Shelf.of(s), s.end(), use(s))
let run = s.run
print(run { $0 }, [s, s].map(\.twice), (s as any Named).named(4), await s.later())
do { try s.fail() } catch { print(error) }
print(s == s, Set([s]).count, Array(s), Parcel.big(1, 2, 3, 4, [5]).words, Parcel<Int>.none.words, Plain<Int>().words)
await usedHere()
