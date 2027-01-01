protocol Div {
    static func / (lhs: Self, rhs: Self) -> Self
}

extension Div {
    static func / (lhs: Self, rhs: Self) -> Self { lhs }
}

struct ConcreteGlobal: Div {
    var x: Int
}

func / (lhs: ConcreteGlobal, rhs: ConcreteGlobal) -> ConcreteGlobal {
    ConcreteGlobal(x: lhs.x / rhs.x)
}

struct Box<T>: Div {
    var x: T
}

func / <T>(lhs: Box<T>, rhs: Box<T>) -> Box<T> { lhs }
func / <U: Div>(lhs: U, rhs: U) -> U { rhs }

struct MemberWins<T>: Div {
    var x: T
    static func / (lhs: MemberWins<T>, rhs: MemberWins<T>) -> MemberWins<T> { lhs }
}

func / <T>(lhs: MemberWins<T>, rhs: MemberWins<T>) -> MemberWins<T> { rhs }

protocol Base {
    static func / (lhs: Self, rhs: Self) -> Self
}

protocol Extra {}

extension Base {
    static func / <T: Base>(lhs: Self, rhs: T) -> Self { lhs }
}

extension Base where Self: Extra {
    static func / <U: Extra>(lhs: Self, rhs: U) -> Self { rhs as! Self }
}

struct ProtoExtWins: Base, Extra {
    var x: Int
}

protocol Low {
    static func / (lhs: Self, rhs: Self) -> Self
}

protocol High: Low {}

func / <T: Low>(lhs: T, rhs: T) -> T { lhs }
func / <T: High>(lhs: T, rhs: T) -> T { rhs }

struct RefinedGlobal: High {
    var x: Int
}

protocol SameParam {
    static func / (lhs: Self, rhs: Self) -> Self
}

func / <T: SameParam>(lhs: T, rhs: T) -> T { lhs }
func / <T: SameParam, U>(lhs: T, rhs: U) -> T { rhs as! T }

struct SameParamWins: SameParam {
    var x: Int
}

protocol ImportedDiv {
    static func / (lhs: Self, rhs: Self) -> Self
}

extension ImportedDiv {
    static func / (lhs: Self, rhs: Self) -> Self { lhs }
}

extension String: ImportedDiv {}

struct Unrelated {}
func == (lhs: Unrelated, rhs: Unrelated) -> Bool { true }
func / (lhs: Unrelated, rhs: Unrelated) -> Unrelated { lhs }

struct Flags: OptionSet {
    let rawValue: Int
    static let a = Flags(rawValue: 1 << 0)
    static let b = Flags(rawValue: 1 << 1)
}
