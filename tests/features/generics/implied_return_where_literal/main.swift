struct PairSeq<A: Sequence, B: Sequence> where A.Element == B.Element {
    let first: A
    let second: B
}
func makePair<S1, S2>(_ s1: S1, _ s2: S2) -> PairSeq<S1, S2> {
    PairSeq(first: s1, second: s2)
}
let bytes: [UInt8] = [1, 2, 3]
let _ = makePair(bytes, [0])
print("ok")
