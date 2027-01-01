struct Shadow {
    let number = 4

    func get() -> Int {
        func read(_ value: Int = number) -> Int { value }
        let number = "wrong"
        return read()
    }
}
