struct Setting {
    let value: String?
}

extension Collection where Element == Setting {
    func firstValue(for getter: (Setting) -> String?) -> String? {
        return lazy.compactMap(getter).first
    }
}

func firstCompacted(_ items: [Int], getter: (Int) -> Int?) -> Int? {
    return items.lazy.compactMap(getter).first
}

func allCompacted(_ items: [Int], getter: (Int) -> Int?) -> [Int] {
    return Array(items.lazy.compactMap(getter))
}

func boundCompactedFirst(_ items: [Int], getter: (Int) -> Int?) -> Int? {
    let values = items.lazy.compactMap(getter)
    return values.first
}

func directCompacted(_ items: [Int], getter: (Int) -> Int?) -> [Int] {
    return items.lazy.compactMap(getter)
}

func parenCompacted(_ items: [Int], getter: (Int) -> Int?) -> Int? {
    return items.lazy.compactMap((getter)).first
}

func lazyMapFirst(_ items: [Int], transform: (Int) -> Int) -> Int? {
    return items.lazy.map(transform).first
}

func lazyFilterFirst(_ items: [Int], pred: (Int) -> Bool) -> Int? {
    return items.lazy.filter(pred).first
}

func lazyFlatMapFirst(_ items: [Int], transform: (Int) -> [Int]) -> Int? {
    return items.lazy.flatMap(transform).first
}

func escapingCompactedFirst(_ items: [Int], getter: @escaping (Int) -> Int?) -> Int? {
    return items.lazy.compactMap(getter).first
}

typealias IntGetter = (Int) -> Int?
func aliasCompactedFirst(_ items: [Int], getter: IntGetter) -> Int? {
    return items.lazy.compactMap(getter).first
}

func chainedFirst(_ items: [Int], pred: (Int) -> Bool, getter: (Int) -> Int?) -> Int? {
    return items.lazy.filter(pred).compactMap(getter).first
}

protocol Base {}
protocol Sub: Base {}
extension Base {
    func pick(_ f: (Int) -> Int?) -> [Int] { f(1).map { [$0] } ?? [] }
}
extension Sub {
    func pick(_ f: @escaping (Int) -> Int?) -> Box { Box() }
}
struct Box { var first: Int? { -999 } }
struct LazyBox: Sub {}

func pickFromSub(_ x: LazyBox, getter: (Int) -> Int?) -> Int? {
    return x.pick(getter).first
}

struct Picker {
    func call(_ f: @escaping (Int) -> Int) -> String { "esc" }
    func call(_ f: (Int) -> Int) -> Int { f(5) }
}

func callNonEscaping(_ p: Picker, _ f: (Int) -> Int) -> Int {
    let result = p.call(f)
    return result
}

func callEscaping(_ p: Picker, _ f: @escaping (Int) -> Int) -> String {
    let result = p.call(f)
    return result
}

let settings = [Setting(value: nil), Setting(value: "found")]
print(settings.firstValue { $0.value } ?? "none")

let nums = [1, 2, 3, 4]
print(firstCompacted(nums) { $0 % 2 == 0 ? $0 * 10 : nil } ?? -1)
print(allCompacted(nums) { $0 > 2 ? $0 : nil })
print(boundCompactedFirst(nums) { $0 == 3 ? 99 : nil } ?? -1)
print(directCompacted(nums) { $0 < 3 ? $0 * 2 : nil })
print(parenCompacted(nums) { $0 == 4 ? 42 : nil } ?? -1)
print(lazyMapFirst(nums) { $0 + 10 } ?? -1)
print(lazyFilterFirst(nums) { $0 > 2 } ?? -1)
print(lazyFlatMapFirst(nums) { [$0, $0 * 2] } ?? -1)
print(escapingCompactedFirst(nums) { $0 == 2 ? 7 : nil } ?? -1)
print(aliasCompactedFirst(nums) { $0 == 1 ? 5 : nil } ?? -1)
print(chainedFirst(nums, pred: { $0 >= 3 }, getter: { $0 == 4 ? 88 : nil }) ?? -1)
print(pickFromSub(LazyBox()) { $0 + 100 } ?? -1)
print(callNonEscaping(Picker()) { $0 * 3 })
print(callEscaping(Picker()) { $0 * 3 })
