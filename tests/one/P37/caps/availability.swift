func modern() -> Int {
    if #available(iOS 99, *) { return 2 }
    return 1
}
