final class Holder<T> {
    var log: [String] = []
    func save(_ value: T) { log.append("\(value)") }

    class func pair() -> (holder: Holder<T>, resolve: (T) -> Void) {
        let holder = Holder<T>()
        return (holder, holder.save)
    }

    class func nested() -> (first: (T) -> Void, opt: ((T) -> Void)?, tag: Int) {
        let holder = Holder<T>()
        return (holder.save, holder.save, 7)
    }
}

func checkGenericTupleFuncElement() -> String {
    let (h1, r1) = Holder<Void>.pair()
    r1(())
    let (h2, r2) = Holder<Int>.pair()
    r2(42)
    let (h3, r3) = Holder<String>.pair()
    r3("ok")
    let (f1, o1, tag) = Holder<Void>.nested()
    f1(())
    o1?(())
    return "\(h1.log.count) \(h2.log) \(h3.log) \(tag)"
}
