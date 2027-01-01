enum OptKey: Hashable { case a, b }

let first: String? = "yes"
let second: String? = nil
let params: [OptKey: String] = [
    (.a, first),
    (.b, second)
].reduce([:]) { (dict: [OptKey: String], pair: (OptKey, String?)) in
    var out = dict
    if let v = pair.1 { out[pair.0] = v }
    return out
}
print(params[.a] ?? "none")
print(params[.b] ?? "none")
