// Multi-block optional merging and joins:
// 1. Finite structs with nested optional tuples / triple optionals / generic wrappers in casts & chains.
// 2. Opened existential associated types in optionals and optional chaining in non-generic functions.
// 3. Ternary, if-expression, and switch-expression joins of generic optional function values.

struct DeepTuple {
    var payload: ((Int, Int), Int)?
}

struct TripleOpt {
    var depth: Int???
}

struct Wrap<T> {
    var inner: T
}

struct DeepWrap {
    var nested: Wrap<Wrap<Wrap<Int>>>
}

func castDeepTuple(_ a: Any) -> Int {
    if let pair = a as? (Int, DeepTuple) {
        return pair.0 + (pair.1.payload?.0.0 ?? 0) + (pair.1.payload?.1 ?? 0)
    }
    return -1
}

func castTripleOpt(_ a: Any) -> Int {
    if let opt = a as? TripleOpt? {
        return ((opt?.depth ?? nil) ?? nil) ?? -2
    }
    return -1
}

func castDeepWrap(_ a: Any) -> Int {
    if let w = a as? Wrap<Wrap<DeepWrap>> {
        return w.inner.inner.nested.inner.inner.inner
    }
    return -1
}

func ignoredDeepCast(_ a: Any) {
    _ = a as? (Int, DeepTuple)
    _ = a as? TripleOpt?
}

protocol DescribableBox {
    associatedtype Value: CustomStringConvertible
    var current: Value? { get }
    func fetch() -> Value?
}

struct IntDescribable: DescribableBox {
    var current: Int?
    func fetch() -> Int? { current }
}

func readOpenedProp(_ box: any DescribableBox) -> String {
    let v: Any? = box.current
    return v.map { "\($0)" } ?? "nil"
}

func readOpenedCall(_ box: any DescribableBox) -> String {
    let v: Any? = box.fetch()
    return v.map { "\($0)" } ?? "nil"
}

func chainOpened(_ box: any DescribableBox) -> String {
    box.current?.description ?? "nil"
}

struct FnHolder<T> {
    var fn: ((T) -> Int)?
}

enum BranchKind {
    case first
    case second
}

func joinTernary<T>(_ h: FnHolder<T>?, _ flag: Bool) -> ((T) -> Int)? {
    flag ? h?.fn : nil
}

func joinIfExpr<T>(_ raw: Any, _ flag: Bool) -> ((T) -> Int)? {
    if flag {
        raw as? (T) -> Int
    } else {
        nil
    }
}

func joinSwitchExpr<T>(_ kind: BranchKind, _ a: ((T) -> Int)?, _ b: ((T) -> Int)?) -> ((T) -> Int)? {
    switch kind {
    case .first: a
    case .second: b
    }
}

func arrayOfOptFn<T>(_ h: FnHolder<T>?) -> [((T) -> Int)?] {
    [h?.fn, nil]
}
