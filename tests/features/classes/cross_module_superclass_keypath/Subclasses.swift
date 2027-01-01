import BaseKit

@MainActor public final class SubPresenter: BasePresenter<Int, Int, Int> {
    public var onFinish: () -> Void = {}
    public var plain: Int = 7
    public let fixed: Int = 8
    public private(set) var privSet: Int = 12
    public var obs: Int = 0 { didSet {} }
}

public final class GenSub<T>: BasePresenter<T, Int, Int> {
    public var onFinish: () -> Void = {}
    public var plain: Int = 9
    public var own: T
    public init(state: T, own: T) {
        self.own = own
        super.init(state: state)
    }
}

public final class PlainSub: PlainBase {
    public var onFinish: () -> Void = {}
    public var plain: Int = 11
}

public func makeGenKP<T>(_ _: T.Type) -> [AnyKeyPath] {
    [\GenSub<T>.onFinish, \GenSub<T>.plain, \GenSub<T>.own]
}

@MainActor public func runCrossModuleKeyPaths() -> String {
    var log = ""
    let sub = SubPresenter(state: 42)
    let kpFn: ReferenceWritableKeyPath<SubPresenter, () -> Void> = \.onFinish
    let kpState: ReferenceWritableKeyPath<SubPresenter, Int> = \.state
    let kpCount: ReferenceWritableKeyPath<SubPresenter, Int> = \.count
    let kpFinal: ReferenceWritableKeyPath<SubPresenter, Int> = \.finalCount
    let kpPlain: ReferenceWritableKeyPath<SubPresenter, Int> = \.plain
    let kpFixed: KeyPath<SubPresenter, Int> = \.fixed
    let kpPriv: KeyPath<SubPresenter, Int> = \.privSet
    let kpObs: ReferenceWritableKeyPath<SubPresenter, Int> = \.obs

    sub[keyPath: kpFn] = { log += "sub;" }
    sub[keyPath: kpFn]()
    sub[keyPath: kpState] = 100
    sub[keyPath: kpCount] += 5
    sub[keyPath: kpFinal] += 3
    sub[keyPath: kpPlain] = 77
    sub[keyPath: kpObs] = 33

    let g = GenSub<String>(state: "s0", own: "o0")
    let gFn: ReferenceWritableKeyPath<GenSub<String>, () -> Void> = \.onFinish
    let gPlain: ReferenceWritableKeyPath<GenSub<String>, Int> = \.plain
    let gOwn: ReferenceWritableKeyPath<GenSub<String>, String> = \.own
    let gState: ReferenceWritableKeyPath<GenSub<String>, String> = \.state
    g[keyPath: gFn] = { log += "gen;" }
    g[keyPath: gFn]()
    g[keyPath: gPlain] = 99
    g[keyPath: gOwn] = "o1"
    g[keyPath: gState] = "s1"
    let genKPs = makeGenKP(String.self)

    let p = PlainSub()
    let pFn: ReferenceWritableKeyPath<PlainSub, () -> Void> = \.onFinish
    p[keyPath: pFn] = { log += "plain;" }
    p[keyPath: pFn]()

    let eqSub = kpFn == \SubPresenter.onFinish && \SubPresenter.onFinish != \SubPresenter.plain && kpState == \SubPresenter.state && kpObs == \SubPresenter.obs
    let eqGen = genKPs[0] == gFn && genKPs[1] == gPlain && genKPs[2] == gOwn && genKPs[0] != genKPs[1]
    let eqPlain = pFn == \PlainSub.onFinish
    return [
        "sub:\(sub[keyPath: kpState]),\(sub[keyPath: kpCount]),\(sub[keyPath: kpFinal]),\(sub[keyPath: kpPlain]),\(sub[keyPath: kpFixed]),\(sub[keyPath: kpPriv]),\(sub[keyPath: kpObs])",
        "gen:\(g[keyPath: gPlain]),\(g[keyPath: gOwn]),\(g[keyPath: gState])",
        "plain:\(p[keyPath: \.a]),\(p[keyPath: \.plain])",
        "eq:\(eqSub),\(eqGen),\(eqPlain)",
        "log:\(log)"
    ].joined(separator: " ")
}
