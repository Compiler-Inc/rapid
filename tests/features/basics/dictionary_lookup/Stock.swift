func stock(of name: String, in shelf: [String: Int]) -> Int {
    if let n = shelf[name] {
        return n
    }
    return -1
}
