import Foundation

func describe<S: Shape>(_ type: S.Type) -> String {
    var s = S(side: 4)
    let before = s.name
    s.name = "changed"
    return "\(S.family), \(before), \(s.name), \(s[7]), \((s + S(side: 5)).area())"
}

func read<R: Reader>(_ r: R) -> String { r.read(3) }

func measure<C: Collection>(_ c: C) -> String { "\(c.isEmpty) \(c.count) \(c.distance(from: c.startIndex, to: c.endIndex))" }

func explain<E: LocalizedError>(_ e: E) -> String { "\(e.errorDescription ?? "none"), \(e.failureReason ?? "none")" }

func isAbove<T: Comparable>(_ a: T, _ b: T) -> Bool { a > b }
