func byLength(_ words: [String]) -> [Int: [String]] { Dictionary(grouping: words) { $0.count } }

func byEnd(_ words: [String]) -> [Character?: [String]] {
    var ends = Dictionary(grouping: words) { $0.last }
    ends[nil, default: []].append("nothing")
    return ends
}
