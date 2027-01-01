import Foundation

struct Pair: Decodable {
    let k: String
    let v: Int
}

struct Defaulted: Decodable {
    var a: Int = 1
    var b: String = "x"
}

struct Extended {
    let x: Int
}

extension Extended {
    init(text s: String) {
        self.x = s.count
    }
}

struct Guarded {
    let x: Int
    @available(*, unavailable)
    init() { fatalError() }
    init(_ x: Int) { self.x = x }
}

struct Disfavored {
    let x: Int
    @_disfavoredOverload
    init(_ s: String) { self.x = s.count }
    init(_ x: Int) { self.x = x }
}

struct CondBox<T> {
    let v: T
    init(_ v: T) { self.v = v }
}

extension CondBox where T == String {
    init(blank: ()) { self.v = "" }
}

extension CondBox where T: Equatable {
    init(pair a: T, _ b: T) { self.v = a }
}

struct Plain {
    let n: Int
}

protocol Tagged {}

struct Alpha: Tagged {
    let x: Int
    init(_ x: Int) { self.x = x }
}

struct Beta: Tagged {
    let y: String
    init(_ y: String) { self.y = y }
}

extension Tagged where Self == Beta {
    init(special s: String) { self.init(s) }
}

class Base {
    let x: Int
    required init(_ x: Int) { self.x = x }
}

class Sub: Base {}

class GrandChild: Sub {}

class GenBase<T> {
    let v: T
    init(_ v: T) { self.v = v }
}

class GenSub<U>: GenBase<U> {}

class IntSub: GenBase<Int> {}

struct Dual {
    let x: Int
    init(_ x: Int) { self.x = x }
    init(_ s: String) { self.x = s.count }
}

func pipe<A, B>(_ f: (A) -> B, _ a: A) -> B { f(a) }
