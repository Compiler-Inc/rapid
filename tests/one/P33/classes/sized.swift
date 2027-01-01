// Generic types whose size depends on their arguments.
struct Box<T> { var v: T }
struct Pair<A, B: Hashable> { var a: A; var n: Int; var b: B? }
struct Mixed<T> { var s: String; var t: T; var h: Held; var u: UInt8 }
enum Maybe<T> { case some(T), none, other }
enum Either<A, B> { case a(A), b(B), c, d }
enum Tree<T> { case leaf(T); indirect case node(Tree<T>, Tree<T>); case empty }
enum Labels<T> { case one(x: T, y: Int), none }
struct Outside<T> {
    struct In { var t: T; var u: UInt8 }
    struct More<U: Equatable> { var u: U; var i: In }
    enum Kind { case plain(T, T), boxed(Box<T>), nothing }
}
struct Wide<A, B, C, D> { var a: A; var b: B; var c: C; var d: D }
struct Tuples<T> { var t: (T, Int32); var f: (T) -> T; var k: T.Type }
struct Weak<T> { weak var w: Held?; var t: T }
struct Linked<T> { var next: [Linked<T>]; var value: T; var more: Box<Box<T>> }
