func ordered(_ n: Int) -> Int {
    defer { print("leaving", n) }
    print("inside", n)
    return n * 2
}
