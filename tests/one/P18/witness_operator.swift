// The source of witness_operator.tt: an operator outside of the type, which has no self.
infix operator ~~
protocol Two { static func ~~ (a: Self, b: Self) -> Bool }
struct Op: Two { var i: Int }
func ~~ (a: Op, b: Op) -> Bool { true }
