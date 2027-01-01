import CoreGraphics
import Foundation

func reading(_ loose: Bool) -> JSONSerialization.ReadingOptions { loose ? [.fragmentsAllowed, .mutableContainers] : [] }

func parse(_ text: String, _ loose: Bool) -> Any? {
    try? JSONSerialization.jsonObject(with: Data(text.utf8), options: reading(loose))
}

func units() -> NSCalendar.Unit { [.year, .month] }

func sameCap(_ a: CGLineCap, _ b: CGLineCap) -> Bool { a == b }

func capCounts(_ all: [CGLineCap]) -> [Int32: Int] {
    var out: [CGLineCap: Int] = [:]
    for c in all { out[c, default: 0] += 1 }
    return Dictionary(uniqueKeysWithValues: out.map { ($0.key.rawValue, $0.value) })
}

func isIn<T: Equatable>(_ one: T, _ all: [T]) -> Bool { all.contains(one) }

func sorted<S: OptionSet>(_ a: S, _ b: S) -> (S, S) { (a.union(b), a.intersection(b)) }
