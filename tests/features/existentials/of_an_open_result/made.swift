protocol Source<Item> { associatedtype Item; var first: Item { get } }
struct One<Item>: Source { var first: Item }
struct Either<A: Source, B: Source>: Source where A.Item == B.Item {
    var a: A, b: B, left: Bool
    var first: A.Item { left ? a.first : b.first }
}
func one<T>(_ t: T) -> One<T> { One(first: t) }
func either<A, B>(_ left: Bool, _ a: A, _ b: B) -> Either<A, B> where A: Source, B: Source, A.Item == B.Item {
    Either(a: a, b: b, left: left)
}
/* What the Item of the result is follows from the arguments. */
func number(_ left: Bool) -> any Source<Int> { either(left, one(1), one(2)) }
func text(_ s: String) -> (any Source<String>)? { either(false, one("a"), either(true, one(s), one("c"))) }
