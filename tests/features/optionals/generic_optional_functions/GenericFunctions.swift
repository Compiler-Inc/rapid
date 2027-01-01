// Optional values wrapping generic function types lowered under the enclosing generic signature.

enum CalcError: Error {
    case negative
}

func wrapFn<T>(_ f: @escaping (T) -> Int) -> ((T) -> Int)? {
    f
}

func nilFn<T>() -> ((T) -> Int)? {
    nil
}

func wrapTupleFn<T>(_ tag: Int, _ f: @escaping (T) -> Int) -> (Int, (T) -> Int)? {
    (tag, f)
}

func nestedWrap<T>(_ f: ((T) -> Int)?) -> ((T) -> Int)?? {
    f
}

func mapFn<T>(_ f: ((T) -> Int)?) -> ((T) -> Int?)? {
    f
}

struct FnBox<T> {
    var cb: ((T) -> Int)?

    mutating func set(_ f: @escaping (T) -> Int) {
        cb = f
    }

    mutating func clear() {
        cb = nil
    }
}

func chainFn<T>(_ box: FnBox<T>?) -> ((T) -> Int)? {
    box?.cb
}

func callChain<T>(_ box: FnBox<T>?, _ value: T) -> Int? {
    box?.cb?(value)
}

func closureReturningOpt<T>(_ keep: Bool, _ f: @escaping (T) -> Int) -> () -> ((T) -> Int)? {
    {
        if keep {
            return f
        }
        return nil
    }
}

protocol ItemMapper {
    associatedtype Item
}

extension ItemMapper {
    func wrapMapper(_ f: @escaping (Item) -> Int) -> ((Item) -> Int)? {
        f
    }

    func nilMapper() -> ((Item) -> Int)? {
        nil
    }
}

struct TextMapper: ItemMapper {
    typealias Item = String
}

func castFn<T>(_ value: Any) -> ((T) -> Int)? {
    value as? (T) -> Int
}

func forceCastOptFn<T>(_ value: Any?) -> ((T) -> Int)? {
    value as! ((T) -> Int)?
}

func wrapThrowing<T, E: Error>(_ f: @escaping (T) throws(E) -> Int) -> ((T) throws(E) -> Int)? {
    f
}

func wrapSendable<T: Sendable>(_ f: @escaping @Sendable (T) -> Int) -> (@Sendable (T) -> Int)? {
    f
}

func sinkOpt<U>(_ value: U?) -> U? {
    value
}

func passWrapped<T>(_ f: @escaping (T) -> Int) -> ((T) -> Int)? {
    sinkOpt(f)
}

func varLocalNil<T>(_ set: Bool, _ f: @escaping (T) -> Int) -> ((T) -> Int)? {
    var result: ((T) -> Int)? = nil
    if set {
        result = f
    }
    return result
}
