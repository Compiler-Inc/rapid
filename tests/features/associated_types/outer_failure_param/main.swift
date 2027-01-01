if #available(macOS 15.0, *) {
    let r = probeOrder()
    print(r.0 == r.1, r.1 == r.2, r.3, r.4, r.5, r.6)
} else {
    print("old")
}
