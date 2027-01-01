let p = PairSeq(b1: [10, 20], b2: ["a", "b"])
let a = p.startIndex
let b = p.index(after: a)
let set: Set<PairSeq<[Int], [String]>.Index> = [a, b, a]
print(set.count, a < b, a == a)
