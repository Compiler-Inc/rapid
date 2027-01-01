struct Reading {
    let number: Int

    func shadowed() -> [Int] {
        func read(_ n: Int = number, _ m: Int = self.number) -> Int { 10 * n + m }
        let number = 8
        let `self` = Reading(number: 9)
        return [read(), read(3), read(2, 1), number, self.number]
    }

    func throughClosure() -> Int {
        func read(_ n: () -> Int = { self.number }) -> Int { n() }
        return { [self = Reading(number: 5)] in self.number + read() }()
    }

    static let seed = 3
    static let value: Int = {
        let n = 4
        func read(_ x: Int = n + seed) -> Int { x }
        return read()
    }()
}

class Source {
    class var seed: Int { 12 }

    func get() -> Int {
        func read(_ x: Int = Self.seed) -> Int { x }
        return read()
    }
}

class AnotherSource: Source {
    override class var seed: Int { 37 }
}

func capture<T>(_ initial: T) -> T {
    func read(_ x: T = initial) -> T { x }
    return read()
}

func ordered() -> [Int] {
    var n = 0
    func mark(_ k: Int) -> Int { n = n * 10 + k; return n }
    func read(_ x: Int = mark(1), _ y: Int = mark(2), z: Int) -> Int { n }
    func lazyRead(_ x: @autoclosure () -> Int = mark(4), run: Bool) -> Int { run ? x() : -1 }
    return [read(z: mark(3)), read(0, 0, z: 1), lazyRead(run: false), lazyRead(run: true), n]
}

func counter(_ seed: Int) -> () -> Int {
    var n = seed
    func read(_ value: Int = n) -> Int { value }
    func next(_ value: Int = read() + 1) -> Int { value }
    return { n += 1; return next() }
}
