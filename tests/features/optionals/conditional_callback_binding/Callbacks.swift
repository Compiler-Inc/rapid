/// Optional callbacks and optional chains in conditional bindings (`if let` / `guard let`).

struct InnerCallback {
    var tag: Int
    var optTag: Int?
    var cb: (() -> Int)?
    var direct: () -> Int
}

struct OuterHolder {
    var inner: InnerCallback?
    var cb: (() -> Int)?
    var optCB: Optional<() -> Int>
    var curried: (() -> (Int) -> Int)?
    var handlers: [(Int) -> Int]
    func makeAdder() -> (Int) -> Int { { $0 + 10 } }
}

struct ShadowedCallback {
    func handler(_ x: Int) -> Int { x * 2 }
    var handler: (() -> Int)?

    func runBare() -> Int {
        if let h = handler { return h() }
        return -1
    }

    func runShorthand() -> Int {
        guard let handler else { return -2 }
        return handler()
    }

    func runMember() -> Int {
        if let h = self.handler { return h() }
        return -3
    }
}

class GenericCallbackBase<T> {
    var callback: T
    init(_ callback: T) { self.callback = callback }
}

final class ConcreteCallbackSub: GenericCallbackBase<(() -> Int)?> {
    func fireShorthand() -> Int {
        if let callback { return callback() }
        return -1
    }

    func fireMember() -> Int {
        guard let f = self.callback else { return -2 }
        return f()
    }
}

struct GenericCallbackBox<T> {
    var value: T
}

extension GenericCallbackBox where T == (() -> Int)? {
    func invokeShorthand() -> Int {
        if let value { return value() }
        return -1
    }

    func invokeMember() -> Int {
        guard let f = self.value else { return -2 }
        return f()
    }
}

protocol CallbackProtocol {
    associatedtype Callback
    var callback: Callback { get }
}

extension CallbackProtocol where Callback == (() -> Int)? {
    func invokeProtocol() -> Int {
        if let callback { return callback() }
        return -1
    }
}

struct ProtocolHolder: CallbackProtocol {
    var callback: (() -> Int)?
}

func bindHolder(_ o: OuterHolder?) -> String {
    var parts: [Int] = []
    if let cb = o?.cb { parts.append(cb()) } else { parts.append(-1) }
    if let cb = o?.optCB { parts.append(cb()) } else { parts.append(-2) }
    if let inner = o?.inner! { parts.append(inner.tag) } else { parts.append(-3) }
    if let tag = o?.inner!.tag { parts.append(tag) } else { parts.append(-4) }
    if let optTag = o?.inner!.optTag! { parts.append(optTag) } else { parts.append(-5) }
    if let fn = o?.inner!.direct { parts.append(fn()) } else { parts.append(-6) }
    if let cb = o?.cb! { parts.append(cb()) } else { parts.append(-7) }
    if let r = o?.cb!() { parts.append(r) } else { parts.append(-8) }
    if let r = o?.makeAdder()(5) { parts.append(r) } else { parts.append(-9) }
    if let r = o?.handlers[0](7) { parts.append(r) } else { parts.append(-10) }
    if let r = o?.curried?()(4) { parts.append(r) } else { parts.append(-11) }
    return parts.map(String.init).joined(separator: " ")
}

func bindCurried(_ o: OuterHolder) -> Int {
    guard let r = o.curried?()(6) else { return -1 }
    return r
}
