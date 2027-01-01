protocol Maybe { associatedtype Wrapped }
extension Optional: Maybe {}
enum Tone { case red }
struct Row { let tone: Tone? }
infix operator <~: ComparisonPrecedence
func <~ <T, C: Collection>(lhs: KeyPath<Row, T>, rhs: C) -> Int
where C.Element == T { 1 }
func <~ <T: Maybe, C: Collection>(lhs: KeyPath<Row, T>, rhs: C) -> Int
where C.Element == T.Wrapped { 2 }
print(\Row.tone <~ [.red])
print(\Row.tone <~ [.none])
