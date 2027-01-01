@available(iOS 27.0.1, *) func n() -> Int { 1 }
func f() -> Int {
    if #available(iOS 27.0.1, macOS 15, *) { return n() }
    if #available(macOS 15, *) { return 5 }
    guard #unavailable(iOS 19) else { return 2 }
    return 3
}
print(f())
