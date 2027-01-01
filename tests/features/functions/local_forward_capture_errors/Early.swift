struct EarlyCapture {
    let n: Int

    func callBeforeDecl() -> Int {
        func read() -> Int { n }
        let k = read()
        let n = 8
        return k
    }

    func defaultOmittedBeforeDecl() -> Int {
        func read(_ x: Int = n) -> Int { x }
        let k = read()
        let n = 8
        return k
    }

    func defaultExplicitBeforeDecl() -> Int {
        func read(_ x: Int = n) -> Int { x }
        let k = read(3)
        let n = 8
        return k
    }

    func closureBeforeDecl() -> Int {
        let k = {
            func read() -> Int { n }
            return read()
        }
        let n = 8
        return k()
    }

    func nestedDoBeforeDecl() -> Int {
        var f: () -> Int
        do {
            func read() -> Int { n }
            f = read
        }
        let n = 8
        return f()
    }
}
