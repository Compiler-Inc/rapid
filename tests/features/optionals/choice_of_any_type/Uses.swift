struct Bad: Error {}

func choices(_ yes: Bool) -> String {
    let number = kept(yes, 4).map(String.init) ?? "no number"
    let text = kept(yes, "text") ?? "no text"
    let one = made(yes) { [1, 2] } ?? []
    let failed: Int?
    do { failed = try made(yes) { throw Bad() } } catch { failed = -1 }
    let both = pair(yes ? 3 : 0)
    let next = step(yes)?(10) ?? 0
    let deep: Int?? = twice(yes, nil)
    return "\(number) \(text) \(one) \(failed ?? 0) \(both?.0 ?? 0) \(both?.1 ?? 0) \(next) \(deep == nil)"
}
