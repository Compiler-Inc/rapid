struct Expr {
    let label: String
}

// Non-Bool return type and throwing operators cannot witness Equatable.==.
func == <T>(lhs: T, rhs: T) -> Expr { Expr(label: "eq") }
func == <T, U>(lhs: T, rhs: U) throws -> Bool { true }

// Foreign protocol constraints & extensions must not block unrelated Equatable/Hashable types.
func == <T: Collection>(lhs: T, rhs: T) -> Bool { true }
func == <T: CustomStringConvertible>(lhs: T, rhs: T) -> Bool { lhs.description == rhs.description }

extension Collection {
    static func == (lhs: Self, rhs: Self) -> Bool { true }
}

protocol Marker {}
func == <A: Marker, B>(lhs: A, rhs: B) -> Bool { true }

protocol Tag {}
func == <T: Tag>(lhs: T, rhs: T) -> Bool { true }

protocol Left {}
protocol Right {}
func == <T: Left>(lhs: T, rhs: T) -> Bool { true }
func == <T: Right>(lhs: T, rhs: T) -> Bool { false }

protocol OrderTag {}
func < <T: OrderTag>(lhs: T, rhs: T) -> Bool { false }
