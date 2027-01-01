struct InitOrder {
    let n: Int

    func callBeforeInit() -> Int {
        func read() -> Int { n }
        let n: Int
        let v = read()
        n = 8
        return v
    }
}
