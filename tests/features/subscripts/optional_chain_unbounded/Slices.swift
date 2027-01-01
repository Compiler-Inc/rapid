func firstSlice(_ opt: String?) -> Substring {
    var out: Substring = ""
    out = opt?[...] ?? ""
    return out
}

func firstSlice(_ opt: String?, fallback: Substring) -> Substring {
    return opt?[...] ?? fallback
}

func sliceLen(_ opt: String?) -> Int {
    let s = opt?[...] ?? ""
    return s.count
}

func lookupOptional(_ dict: [String: Int]?, key: String) -> Int {
    return dict?[key] ?? -1
}
