// Protocol witnesses returning/taking isolated callbacks inside tuples & optionals
@MainActor
protocol CallbackSource {
    func makePair() -> (@MainActor (Int) -> Int, @MainActor (String) -> String)
    func acceptOptional(_ pair: (@MainActor (Int) -> Int, Int)?) -> Int
    func nested() -> () -> @MainActor (Int) -> Int
}

@MainActor
struct LiveSource: CallbackSource {
    var scale: Int
    func makePair() -> (@MainActor (Int) -> Int, @MainActor (String) -> String) {
        let s = scale
        return ({ $0 * s }, { $0.uppercased() })
    }
    func acceptOptional(_ pair: (@MainActor (Int) -> Int, Int)?) -> Int {
        guard let (fn, x) = pair else { return -1 }
        return fn(x)
    }
    func nested() -> () -> @MainActor (Int) -> Int {
        let s = scale
        return { { x in x + s } }
    }
}

@MainActor
func drive<S: CallbackSource>(_ src: S) {
    let (f, g) = src.makePair()
    print(f(7), g("hello"))
    print(src.acceptOptional(({ $0 + 10 }, 5)), src.acceptOptional(nil))
    let maker = src.nested()
    let cb = maker()
    print(cb(100))
}

await MainActor.run {
    drive(LiveSource(scale: 3))
}
