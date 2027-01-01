protocol Valued { func value() -> Int }
struct One: Valued { func value() -> Int { return 1 } }

protocol Opening { associatedtype T: Valued; func open() -> T }
struct Fixed<T>: Opening {
    var kept: T
    func open() -> One { return One() }
}

protocol Bare { associatedtype T }
struct ByName<T>: Bare { var x: T }

protocol Ready { associatedtype T = Int }
struct Named<T>: Ready { var x: T }
struct Unnamed<S>: Ready { var x: S }

enum Grade: Int { case low = 1, high = 5 }
