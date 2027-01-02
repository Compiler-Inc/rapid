@inline(never)
func require(_ value: Bool) { precondition(value) }

@inline(never)
func makeSet(_ values: [Int]) -> Set<Int> {
    Set(values)
}

@inline(never)
func extend(_ initial: Set<Int>, _ values: [Int]) -> Set<Int> {
    var result = initial
    result.formUnion(values)
    return result
}

@inline(never)
func unsigned(_ values: [UInt64]) -> Set<UInt64> {
    Set(values)
}

let numbers = [0, -2, 9, Int.min, -2, Int.max, 9, 9, 0]
let original = makeSet(numbers)
require(original.count == 5)
require(original.contains(-2))
require(original.contains(Int.min))
require(original.contains(Int.max))
require(makeSet([]).isEmpty)
require(makeSet([1, 1, 1]).count == 1)
require(extend([], []) == makeSet([]))
require(extend([], numbers) == original)
let larger = extend(original, [-2, 1, 2, 1, 9])
require(larger.count == 7)
require(larger.contains(1))
require(larger.contains(2))
require(!original.contains(1))
require(!original.contains(2))
let reserved = Set<Int>(minimumCapacity: 100)
let updated = extend(reserved, numbers)
require(reserved.isEmpty)
require(updated == original)
require(updated.capacity >= 100)

let words = unsigned([0, UInt64.max, 1, UInt64.max, 0])
require(words.count == 3)
require(words.contains(UInt64.max))
let many = Array(-700..<700) + Array(-50..<300)
var result = makeSet(many)
let saved = result
require(result.remove(17) == 17)
require(saved.contains(17))
require(result.count == 1399)
require(saved.count == 1400)
for i in -700..<700 {
    require(result.contains(i) == (i != 17))
}

struct Key: Hashable {
    let value: Int
    func hash(into hasher: inout Hasher) { hasher.combine(0) }
}

@inline(never)
func collisions(_ keys: [Key]) -> Set<Key> { Set(keys) }

let keys = collisions([Key(value: 0), Key(value: 1), Key(value: 1)])
require(keys.count == 2)
require(keys.contains(Key(value: 0)))

// Calls in an entry block must read the same table after a split.
@inline(never)
func add(_ value: Int, to set: inout Set<Int>) { set.insert(value) }

@inline(never)
func addText(_ value: String, to set: inout Set<String>) { set.insert(value) }

@inline(never)
func hasText(_ set: Set<String>, _ key: String) -> Bool { set.contains(key) }

var ints = Set<Int>(minimumCapacity: 200)
var strings = Set<String>(minimumCapacity: 200)
for i in 0..<200 {
    add(i, to: &ints)
    addText(String(i), to: &strings)
}
for i in 0..<200 {
    require(ints.contains(i))
    require(hasText(strings, String(i)))
}
require(strings.count == 200)
require(!hasText(strings, "absent"))
