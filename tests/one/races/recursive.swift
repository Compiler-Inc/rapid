// Types that contain each other. Which of them may be shared depends on what stands first.
func at(_ f: @Sendable () -> Void) { f() }
class NS { var n = 1 }
@MainActor protocol MP {}

indirect enum Tree { case leaf(Int), node(Tree) }
struct S1: Sendable { let t: Tree }
let g1 = Tree.leaf(1)
func f1(_ t: Tree) { at { print(t) } }

struct Node2 { var n: [Node2] }
struct H2 { var n: [Node2] }
func f2(_ t: Node2, _ h: H2) { at { print(t, h) } }

struct H3 { var n: [Node3] }
struct Node3 { var n: [Node3] }
func f3(_ t: Node3, _ h: H3) { at { print(t); print(h) } }

indirect enum A4 { case a(B4), n }
struct B4 { var a: A4 }
func f4(_ t: B4, _ u: A4) { at { print(t); print(u) } }

indirect enum T5 { case n(T5, T5), e }
indirect enum L5 { case n(Int, L5?), e }
func f5(_ t: T5, _ l: L5) { at { print(t); print(l) } }

struct H6 { var n: Node6 }
struct Node6 { var n: [Node6] }
struct H7 { var n: [Node7]? }
struct Node7 { var n: [Node7] }
struct H8: Sendable { var n: [Node8] }
struct Node8 { var n: [Node8] }
func f8(_ t: Node6, _ u: Node7, _ v: Node8) { at { print(t); print(u); print(v) } }

struct Node9 { struct I { var n: [Node9] }; var i: [I]; var n: [Node9] }
struct A10 { var b: [String: B10] }
struct B10 { var a: [A10] }
func f10(_ t: Node9, _ u: A10, _ v: B10) { at { print(t); print(u); print(v) } }

let g11: [Node11] = []
struct Node11 { var n: [Node11] }
func f11(_ t: Node11) { at { print(t) } }

struct Box12<T> { var v: T }
extension Box12: Sendable where T: Sendable {}
struct N12 { var b: [Box12<N12>] }
indirect enum J12 { case a([J12]), o([String: J12]), s(String), n }
func f12(_ t: N12, _ u: J12) { at { print(t); print(u) } }

struct S13: Sendable { @MainActor var a: NS; @MainActor init() { a = NS() } }
struct S14 { @MainActor var a: NS; @MainActor init() { a = NS() } }
struct S15: Sendable { @MainActor var a = 1; @MainActor static var b = NS() }
struct S16: Sendable { var a: any MP }
final class S17: Sendable { @MainActor var a: NS; @MainActor init() { a = NS() } }
func f17(_ t: S14, _ u: any MP) { at { print(t); print(u) } }
@usableFromInline struct S18 { var n = 0 }
@frozen @usableFromInline struct S19 { var n = 0 }
func f18(_ t: S18, _ u: S19) { at { print(t); print(u) } }
