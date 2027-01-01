// The other half of ../run_opaque.swift.
@inline(never) func called<T: P>(_ x: T) -> String { "\(T.self) \(x.p())" }
@inline(never) func calledTwo<T: P2>(_ x: T) -> String { "\(T.self) \(x.p()) \(x.q())" }
@inline(never) func count<T: Hashable>(_ x: [T]) -> String { "\(T.self) \(Set(x).count)" }
@inline(never) func kind<T>(_ x: T) -> String { "\(T.self)" }
@inline(never) func through<T: P2>(_ x: T) -> String { calledTwo(boxed(x)) + " " + called(Box(v: boxed(x)).twice) }

@main struct Main {
    static func main() {
        here()
        print(calledTwo(plain()), calledTwo(boxed(S(v: 2))), calledTwo(boxed(boxed(plain()))))
        let two = pair(S(v: 3))
        print(called(two.0), calledTwo(two.1), made(makes(S(v: 4))), called(makes(plain()).make()))
        print(count([same(1), same(2), same(1)]), count([same("a"), same("a")]), called(deep(Second(v: S(v: 5)))))
        print(kind(Box(v: 1).again()), called(Box(v: S(v: 6)).twice), called(Box(v: 0).with(S(v: 7))), called([S(v: 8)][some: 0]))
        print(through(S(v: 9)), depth(Screen().body, 0), depth(Row(c: Text()).body, 1), depth(Pad(c: Screen()).body.body, 1))
    }
}
