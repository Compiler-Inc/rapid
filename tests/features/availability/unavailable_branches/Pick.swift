/// The newer overload is the better one wherever the system is sure to have it.
func pick(_ n: Int, _ more: Int = 0) -> String { "old \(n)" }
@available(macOS 26, iOS 26, *) func pick(_ n: Int) -> String { "new \(n)" }

func plain() -> String { if #unavailable(macOS 26, iOS 26) { pick(1) } else { pick(2) } }
func after(_ go: Bool) -> String {
    if #unavailable(macOS 26, iOS 26) { return pick(3) }
    return go ? pick(4) : ""
}
func chain(_ go: Bool) -> String {
    if go { return pick(5) } else if #unavailable(macOS 26, iOS 26) { return pick(6) } else if pick(7).isEmpty { return "" } else { return pick(8) }
}
func beside(_ go: Bool) -> String {
    if #unavailable(macOS 26, iOS 26), go { return pick(9) } else { return pick(10) }
}
func several() -> String {
    if #unavailable(macOS 12, iOS 15), #unavailable(macOS 26, iOS 26) { return pick(11) } else { return pick(12) }
}
func lower() -> String { if #unavailable(macOS 12, iOS 15) { return pick(13) } else { return pick(14) } }
func guarded() -> String {
    guard #unavailable(macOS 26, iOS 26) else { return pick(15) }
    return pick(16)
}
func looped() -> String {
    while #unavailable(macOS 26, iOS 26) { return pick(17) }
    return pick(18)
}
func value() -> String {
    let text = if #unavailable(macOS 26, iOS 26) { pick(19) } else { pick(20) }
    return text + " " + pick(21)
}
