func show<S: Sequence>(_ values: S, label: (S.Element) -> (n: Int, name: String?)?) {
    for value in values {
        if let pair = label(value) {
            print(pair.n, pair.name ?? "-")
        }
    }
}

let label: (Int, String) -> (Int, String?)? = { i, s in (i, s) }
show(["a", "", "b"].lazy.filter { !$0.isEmpty }.enumerated(), label: label)
