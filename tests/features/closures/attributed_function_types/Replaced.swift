func replace(_ work: inout () -> Void) {
    work()
    work = { print("new") }
}
