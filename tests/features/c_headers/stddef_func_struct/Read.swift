import StddefFuncs

func runStddefFuncs() -> String {
    let pair = make_span_pair(7, -3)
    let table = make_callback_table()
    let m = table.measure?("hi", 4) ?? -1
    let ok = table.accepts(pair.count)
    var seen: Int = 10
    table.visit?(nil, 5, &seen)
    return "\(pair.count) \(pair.delta) \(m) \(ok) \(seen)"
}
