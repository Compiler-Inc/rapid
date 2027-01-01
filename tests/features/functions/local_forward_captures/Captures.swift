let globalN = 2

struct ScopeHolder {
    let n: Int

    func memberVsLater() -> Int {
        func read() -> Int { n }
        let n = 8
        return read()
    }

    func mutableLater() -> Int {
        func read() -> Int { n }
        var n = 8
        n += 1
        return read()
    }

    func nestedInnerWins() -> Int {
        func read() -> Int {
            func inner() -> Int { n }
            let n = 4
            return inner()
        }
        let n = 8
        return read()
    }

    func guardNotVisible(_ x: Int?) -> [Int] {
        func readBody() -> Int { n }
        func readDefault(_ v: Int = n) -> Int { v }
        guard let n = x else { return [-1, -1] }
        return [readBody(), readDefault(), n]
    }

    func closureIgnoresLater() -> Int {
        let read = { n }
        let n = 8
        return read()
    }

    func closureInsideLocalFunc() -> Int {
        func read() -> Int {
            let k = { n }
            return k()
        }
        let n = 8
        return read()
    }

    func explicitAndShadowSelf() -> [Int] {
        func readExplicit() -> Int { self.n }
        func readImplicit() -> Int { n }
        let `self` = ScopeHolder(n: 8)
        return [readExplicit(), readImplicit(), self.n]
    }

    func tupleAndDeferredInit() -> [Int] {
        func readTuple() -> Int { a }
        func readLate() -> Int { b }
        let (a, _) = (7, 1)
        let b: Int
        b = 6
        return [readTuple(), readLate()]
    }

    func deferAndRecursion() -> [Int] {
        var log: [Int] = []
        func run() -> Int {
            func read(_ k: Int) -> Int { k > 0 ? read(k - 1) : n }
            defer { log.append(read(2)) }
            let n = 8
            return n
        }
        let result = run()
        return [result] + log
    }

    func unusedForward() -> Int {
        func read() -> Int { n }
        return 0
        let n = 8
    }
}

func fileVsLater() -> Int {
    func read() -> Int { globalN }
    let globalN = 8
    return read()
}

func priorAndOuterWin(_ n: Int) -> [Int] {
    func readParam() -> Int { n }
    let a = {
        let m = 2
        do {
            func readOuter() -> Int { m }
            let m = 8
            return readOuter()
        }
    }()
    let n = 8
    return [readParam(), a]
}

func plainForward() -> Int {
    func read() -> Int { n }
    let n = 8
    return read()
}
