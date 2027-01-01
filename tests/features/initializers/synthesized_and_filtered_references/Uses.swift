func run() {
    let dict = ["a": 1, "b": 2]
    let p1 = dict.map(Pair.init).sorted { $0.k < $1.k }.map { "\($0.k)=\($0.v)" }
    let p2 = dict.map(Pair.init(k:v:)).sorted { $0.k < $1.k }.map { "\($0.k):\($0.v)" }
    let makePair: (String, Int) -> Pair = Pair.init
    let p3 = makePair("c", 3)

    let makeEmpty: () -> Defaulted = Defaulted.init
    let makeFull: (Int, String) -> Defaulted = Defaulted.init
    let makeNamed: (Int, String) -> Defaulted = Defaulted.init(a:b:)
    let d1 = makeEmpty()
    let d2 = makeFull(4, "y")
    let d3 = makeNamed(5, "z")

    let ex1 = [10, 20].map(Extended.init).map { $0.x }
    let ex2 = ["hi", "there"].map(Extended.init).map { $0.x }

    let g = Guarded.init
    let df = Disfavored.init
    let cb1: (Int) -> CondBox<Int> = CondBox<Int>.init
    let cb2 = CondBox<Plain>.init
    let al = Alpha.init
    let optDual: ((Int) -> Dual)?? = Dual.init
    let piped1 = pipe(Dual.init, "hello")
    let piped2 = pipe(Dual.init, 9)

    let subs = [1, 2].map(Sub.init).map { $0.x }
    let grand = [3, 4].map(GrandChild.init).map { $0.x }
    let gsubs = [5, 6].map(GenSub.init).map { $0.v }
    let gsubs2 = [7].map(GenSub<Int>.init).map { $0.v }
    let isubs = [8, 9].map(IntSub.init).map { $0.v }

    print(p1, p2, "\(p3.k)=\(p3.v)")
    print(d1.a, d1.b, d2.a, d2.b, d3.a, d3.b)
    print(ex1, ex2)
    print(g(11).x, df(12).x, cb1(13).v, cb2(Plain(n: 14)).v.n, al(15).x)
    print(optDual??(16).x ?? -1, piped1.x, piped2.x)
    print(subs, grand, gsubs, gsubs2, isubs)
}
