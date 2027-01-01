protocol Fields {}
protocol Schema: Fields {}
protocol Record: AnyObject, Schema {
    associatedtype IDValue: Equatable
    var rawID: Any { get }
}

protocol Prop {
    associatedtype Owner: Fields
    associatedtype Value
}

final class IDProp<Owner: Record, Value: Equatable>: Prop {
    let val: Value
    init(_ val: Value) { self.val = val }
}

extension Record {
    var _$id: IDProp<Self, IDValue> { rawID as! IDProp<Self, IDValue> }
}

struct QueryFilter<R: Fields> {
    let label: String
}

struct Query<R: Schema> {
    func whereFilter(_ f: QueryFilter<R>) -> String { f.label }
}

func == <R: Fields, F: Prop>(lhs: KeyPath<R, F>, rhs: F.Value) -> QueryFilter<R> {
    QueryFilter(label: "eq")
}

struct QueryVal {
    static func list(_ xs: [Int]) -> QueryVal { QueryVal() }
}

infix operator ~~
func ~~ <R: Schema, F: Prop>(lhs: KeyPath<R, F>, rhs: QueryVal) -> QueryFilter<R> {
    QueryFilter(label: "in")
}
func ~~ <R: Schema, F: Prop, C: Collection>(lhs: KeyPath<R, F>, rhs: C) -> QueryFilter<R>
    where C.Element == F.Value
{
    lhs ~~ .list(rhs.map { _ in 1 })
}

final class User: Record {
    typealias IDValue = Int
    var rawID: Any = IDProp<User, Int>(9)
}

func run<R: Record>(_ q: Query<R>, _ id: R.IDValue) -> String {
    q.whereFilter(\._$id == id)
}

let q = Query<User>()
print(run(q, 9))
print(q.whereFilter(\._$id ~~ [1, 2]))
