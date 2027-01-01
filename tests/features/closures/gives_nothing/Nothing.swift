func f(_ n: [Int]) -> ([Void], [()?], [(Int, Int)], [(a: Int, b: String)]) {
    (n.map { _ in () }, n.map { $0 > 1 ? () : nil }, n.map { ($0, 1) }, n.map { x in (x, "\(x)") })
}
func g<T>(_ f: () -> T) -> T { f() }
func h<T>(_ x: T) -> T { x }
func wrapped() -> (Void?, [Void], [Void]) { let v: Void? = (); return (v, [(), ()], [1].map { $0 > 1 ? () : () }) }
