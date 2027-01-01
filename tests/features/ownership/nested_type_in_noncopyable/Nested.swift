public protocol Dec: ~Copyable {
    var tag: Int { get }
}

public struct CopyDec: Dec {
    public let tag: Int
    public init(_ tag: Int) { self.tag = tag }
}

public struct NonCopyDec: Dec, ~Copyable {
    public let tag: Int
    public init(_ tag: Int) { self.tag = tag }
}

public enum SampleError: Error {
    case bad(Int)
}

public final class Handler<Decoder: Dec & ~Copyable> {
    @usableFromInline
    enum DecodeMode {
        case normal
        case last
    }

    @usableFromInline
    enum RemovalState {
        case notAddedToPipeline
        case notBeingRemoved
        case removalStarted
        case removalCompleted
        case handlerRemovedCalled
    }

    @usableFromInline
    enum State {
        case active
        case leftoversNeedProcessing
        case done
        case error(Error)

        @inlinable
        var isFinal: Bool {
            switch self {
            case .active, .leftoversNeedProcessing: return false
            case .done, .error: return true
            }
        }
    }

    @usableFromInline
    struct Level1 {
        @usableFromInline
        enum Level2 {
            case alpha
            case beta
        }
        var l2: Level2
        func read() -> Level2 { l2 }
    }

    @usableFromInline
    struct InnerNC: ~Copyable {
        @usableFromInline
        enum Deep {
            case up
            case down
        }
        var deep: Deep
    }

    @usableFromInline
    enum Boxed<U> {
        case some(U)
        case none
    }

    var mode: DecodeMode = .normal
    var removal: RemovalState = .notAddedToPipeline
    var state: State = .active
    var level1: Level1 = Level1(l2: .alpha)
    var inner: InnerNC = InnerNC(deep: .up)
    var boxed: Boxed<Int> = .some(42)
}

public struct Pair<A: ~Copyable, B> {
    public enum Side {
        case left
        case right
    }
    public var side: Side
    public var right: B
}

public struct NCBox<D: Dec & ~Copyable>: ~Copyable {
    public enum Kind {
        case one
        case two
    }
    public enum Payload {
        case value(Int)
        case empty
    }
    public var kind: Kind
    public var payload: Payload
}

public func describeCopy() -> String {
    let h = Handler<CopyDec>()
    h.mode = .last
    h.removal = .removalStarted
    h.state = .error(SampleError.bad(7))
    h.level1 = Handler<CopyDec>.Level1(l2: .beta)
    h.inner = Handler<CopyDec>.InnerNC(deep: .down)
    let mEq = (h.mode == .last) && (h.mode != .normal)
    let rEq = (h.removal == .removalStarted)
    let l2Eq = (h.level1.read() == .beta)
    let dEq = (h.inner.deep == .down)
    let bVal: Int
    switch h.boxed {
    case .some(let v): bVal = v
    case .none: bVal = -1
    }
    let errCode: Int
    switch h.state {
    case .error(let e):
        if case SampleError.bad(let c) = e { errCode = c } else { errCode = -1 }
    default: errCode = -2
    }
    return "\(mEq) \(rEq) \(h.state.isFinal) \(errCode) \(l2Eq) \(dEq) \(bVal)"
}

public func describeNonCopy() -> String {
    let h = Handler<NonCopyDec>()
    h.mode = .normal
    h.removal = .handlerRemovedCalled
    h.state = .leftoversNeedProcessing
    let p = Pair<NonCopyDec, Int>(side: .right, right: 99)
    let nc = NCBox<NonCopyDec>(kind: .two, payload: .value(13))
    let pVal: Int
    switch nc.payload {
    case .value(let v): pVal = v
    case .empty: pVal = -1
    }
    return "\(h.mode == .normal) \(h.removal == .handlerRemovedCalled) \(h.state.isFinal) \(p.side == .right) \(p.right) \(nc.kind == .two) \(pVal)"
}
