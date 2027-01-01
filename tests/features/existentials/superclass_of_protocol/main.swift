let panel = Panel("door")
let weight = Weight()
var holder = Holder(it: panel, other: nil, heavy: weight)
print(holder.it.title, lift(holder.it), holder.other == nil)
holder.other = panel
print(holder.other?.level ?? 0, holder.heavy.press(), holder.heavy.weight)

for pick in [Pick.first(panel), .second(panel), .nothing, .all] { print(describe(pick)) }
for pick in [HeavyPick.one(weight), .two(weight), .none, .some, .many] { print(describe(pick)) }

/* The bytes of what has no object, as another module would read them. */
func bytes<T>(_ value: T) -> [UInt8] { withUnsafeBytes(of: value) { Array($0) } }
print(bytes(Pick.nothing), bytes(Pick.all))
print(bytes(HeavyPick.some), bytes(HeavyPick.many))
print(MemoryLayout<Holder>.size, MemoryLayout<Pick>.size)

let more: any ShowingMore = panel
let base: Base = more
print(more.more(), base.level, more is Panel)
