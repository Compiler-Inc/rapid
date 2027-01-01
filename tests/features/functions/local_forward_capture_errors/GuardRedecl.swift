struct GuardRedecl {
    let n: Int

    func afterGuard() -> Int {
        func read() -> Int { n }
        guard let n = Optional(7) else { return 0 }
        let n = 8
        return read()
    }

    func priorGuard() -> Int {
        guard let n = Optional(7) else { return 0 }
        func read() -> Int { n }
        let n = 8
        return read()
    }
}
