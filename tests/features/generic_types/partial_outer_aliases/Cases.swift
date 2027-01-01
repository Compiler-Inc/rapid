struct Outer<T> {
    struct Inner<U> {
        var first: T
        var second: U
    }
    typealias Alias = Inner
    typealias PairAlias<U> = (T, U)
    struct Mid {
        struct Leaf<U> {
            var first: T
            var second: U
        }
    }
}

extension Outer {
    typealias ExtAlias = Inner
    func makeExt<U>(_ u: U, _ t: T) -> ExtAlias<U> {
        ExtAlias(first: t, second: u)
    }
}

extension Outer where T == Int {
    typealias IntAlias = Inner
}

struct Wrap<A> {
    typealias WP = Outer<A>.Inner
    typealias WQ = Outer<A>.Alias
    func make<B>(_ a: A, _ b: B) -> WP<B> {
        WP(first: a, second: b)
    }
}

typealias IntOuter = Outer<Int>
typealias P = Outer<Int>.Inner
typealias Q = Outer<Int>.Alias
typealias R = Q
typealias Deep = Outer<Int>.Mid.Leaf
typealias IntP = Outer<Int>.IntAlias
typealias FromAlias = IntOuter.Inner
typealias GenP = Outer<Int>.PairAlias

func makeWithOuter<V>(_ v: V) -> Outer<V>.Alias<Int> {
    Outer<V>.Alias(first: v, second: 9)
}

func runPartialOuterAliases() {
    let p: P<String> = P(first: 1, second: "a")
    let q: Q<String> = Q(first: 2, second: "b")
    let r: R<String> = R(first: 3, second: "c")
    let d: Deep<String> = Deep(first: 4, second: "d")
    let ip: IntP<String> = IntP(first: 5, second: "e")
    let direct: Outer<Int>.IntAlias<String> = Outer<Int>.IntAlias(first: 6, second: "f")
    let fa: FromAlias<String> = FromAlias(first: 7, second: "g")
    let gp: GenP<String> = (8, "h")
    let w1: Wrap<Int>.WP<String> = Wrap<Int>().make(10, "i")
    let w2: Wrap<Int>.WQ<String> = Wrap<Int>.WQ(first: 11, second: "j")
    let ext = Outer<Int>.ExtAlias<String>(first: 12, second: "k")
    let extFn = makeWithOuter("m")
    let made = ext.first + p.first + q.first + r.first + d.first + ip.first + direct.first + fa.first + gp.0 + w1.first + w2.first + extFn.second
    let words = [p.second, q.second, r.second, d.second, ip.second, direct.second, fa.second, gp.1, w1.second, w2.second, ext.second, extFn.first].joined(separator: "")
    print(made, words)
}
