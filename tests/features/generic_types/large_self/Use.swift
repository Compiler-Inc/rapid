func use<K: Hashable, I>(_ s: Shelf<K, I>) -> String { s.words + " " + s.end() + " \(s.run { $0 * 5 })" }
func usedHere() async {
    var s = Shelf<String, Double>(count: 4)
    s.more(); s.twice += 1
    print(s.words, s.count, s[7], use(s), await s.later(), Parcel<Bool>.none.words, Shelf<Int8, Int>.of(Shelf()))
}
