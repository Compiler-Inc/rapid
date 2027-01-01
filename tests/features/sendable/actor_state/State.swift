/* Properties of an actor in types and inits that belong to none, where nothing goes from one to the other. */
final class Box { var n = 0 }
@MainActor func make() -> Int { 7 }
@MainActor final class Free { var n = 4; nonisolated init() {} }
@MainActor final class Plain { var n = 5 }

final class Counts: Sendable { @MainActor var n = 1; let name = "counts" }
final class Holds { @MainActor var box = Box(); init() {} }
struct Sets { @MainActor var n = make(); init(_ n: Int) { self.n = n } }
struct Made { @MainActor var free = Free(); @MainActor var plain = Plain(); var x = 2 }
struct Works { @MainActor var work: @MainActor () -> Int = { make() } }
struct Any2<T: Sendable> { @MainActor var a: T; @MainActor var b: T }
class Reads { @MainActor var n = 3; let seen: Int; init(by k: Int) { seen = k; n = k * 2; print("in init", n) } }
struct Copies { @MainActor var box: Box; @MainActor init(_ n: Int) { box = Box(); box.n = n } }
@MainActor final class Late { var box: Box?; nonisolated init() {} }

/* Types that contain each other and may be shared. */
struct Node { var name: String; var below: [Node] = [] }
struct Forest { var trees: [Node] }
struct Left { var right: [String: Right] = [:] }
struct Right { var left: [Left] = [] }
indirect enum Json { case list([Json]), map([String: Json]), text(String), none }
indirect enum Chain { case link(Int, Chain?), end }

func count(_ n: Node) -> Int { n.below.reduce(1) { $0 + count($1) } }
func length(_ c: Chain?) -> Int { if case .link(_, let next)? = c { return 1 + length(next) }; return 0 }

func shared() async -> [Int] {
    let forest = Forest(trees: [Node(name: "a", below: [Node(name: "b"), Node(name: "c")])])
    let left = Left(right: ["x": Right(left: [Left()])]), json = Json.map(["k": .list([.text("t"), .none])])
    let chain = Chain.link(1, .link(2, nil))
    let task = Task { () -> [Int] in
        var parts = 0
        if case .map(let m) = json, case .list(let l)? = m["k"] { parts = l.count }
        return [count(forest.trees[0]), left.right["x"]!.left.count, parts, length(chain)]
    }
    return await task.value
}

@MainActor func onMain() {
    let counts = Counts(), holds = Holds()
    counts.n += 1
    holds.box.n += 3
    let sets = Sets(9), made = Made(), works = Works(), both = Any2(a: 1, b: 2), reads = Reads(by: 4), copies = Copies(6), late = Late()
    late.box = copies.box
    print(counts.n, counts.name, holds.box.n, sets.n, made.free.n, made.plain.n, made.x, works.work())
    print(both.a + both.b, reads.n, reads.seen, copies.box.n, late.box!.n)
}
