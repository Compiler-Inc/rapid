struct Reader {
    let known: Set<String>, last: String, first: String?
    init(_ k: String) {
        known = Memory.open[k] ?? []
        last = Memory.last ?? "none"
        first = known.first ?? Memory.last
    }
    var line: String { guard let l = Memory.last else { return "no" }; if let o = Memory.open[l] { return "\(o)" }; return l + "\(Memory.both)" }
}
func sums(_ b: Box<Int>) -> Int { b.items.reduce(total, +) + Holder.made + b.items.count }
