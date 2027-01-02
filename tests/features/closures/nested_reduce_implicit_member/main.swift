enum Eval: Equatable {
    case known(Bool)
    case other
    func and(_ rhs: Eval) -> Eval {
        switch (self, rhs) {
        case (.known(false), _), (_, .known(false)): .known(false)
        case (.known(true), let r): r
        case (let l, .known(true)): l
        default: .other
        }
    }
    func or(_ rhs: Eval) -> Eval {
        switch (self, rhs) {
        case (.known(true), _), (_, .known(true)): .known(true)
        case (.known(false), let r): r
        case (let l, .known(false)): l
        default: .other
        }
    }
}
func eval(_ x: Int) -> Eval { x > 0 ? .known(true) : .known(false) }
func evalSeq(_ d: [[Int]]) -> Eval {
    d.map { ops in
        ops.map(eval).reduce(.known(true)) { $0.and($1) }
    }
    .reduce(.known(false)) { $0.or($1) }
}
print(evalSeq([[1, 0], [1, 1]]))
print(evalSeq([[1, 0], [0, 0]]))
