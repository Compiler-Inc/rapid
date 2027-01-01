enum Tone { case red, blue }
struct Row { let tone: Tone }
struct Match<Root> { let count: Int }
infix operator ~~: ComparisonPrecedence
func ~~ <Root, T, Values: Collection>(lhs: KeyPath<Root, T>, rhs: Values) -> Match<Root>
where Values.Element == T {
    Match(count: rhs.count)
}
let match: Match<Row> = \.tone ~~ [.red, .blue]
print(match.count)
let empty: Match<Row> = \.tone ~~ []
print(empty.count)
