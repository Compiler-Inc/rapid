struct Handle: ~Copyable {
    let n: Int
    consuming func close() -> Int { return n }
}
