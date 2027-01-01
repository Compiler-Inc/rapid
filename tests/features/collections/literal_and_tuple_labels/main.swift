let s = TinySet([1, 2, 3, 4]).keep { $0.isMultiple(of: 2) }
print(s)

let labeled: [(key: String, value: Int)] = [(key: "a", value: 1)]
let unlabeled: [(String, Int)] = [("a", 1)]
print(TinyPairMap(entries: labeled).tag)
print(TinyPairMap(entries: unlabeled).tag)
