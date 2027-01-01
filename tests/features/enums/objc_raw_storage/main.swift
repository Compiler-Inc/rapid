import Foundation

print(MemoryLayout<Signal>.size, MemoryLayout<Signal?>.size, MemoryLayout<Signal??>.size, MemoryLayout<Level?>.size)
print(MemoryLayout<Only>.size, MemoryLayout<Only?>.size, MemoryLayout<Mixed>.size, MemoryLayout<Pair>.size, MemoryLayout<Pair>.stride)
for signal in [Signal.red, .amber, .green, .blue] { print(word(signal), signal.rawValue) }
for raw in [-4, -3, -2, 0, 40, 41] as [Int32] { print(raw, Signal(rawValue: raw).map(word) ?? "none") }
for level in [Level.low, .middle, .high] { print(describe(level), isHigh(level), level.rawValue) }
for mixed in [Mixed.signal(.green), .signal(.red), .level(.low), .level(.middle), .nothing, .all] { print(describe(mixed)) }
print(describe(unsafeBitCast(UInt8(3), to: Level.self)))

let pair = Pair(level: .high, signal: nil, only: .one)
let other = Pair(level: .low, signal: .blue, only: .one)
print(pair.level.rawValue, pair.signal == nil, pair.only.rawValue, other.signal.map(word) ?? "none")

let lamp = Lamp(), street = Street()
lamp.owner = street
print(word(lamp.turn(to: .green)), word(lamp.turn(to: .red)), word(lamp.before!))
print(street.log)
print(lamp.value(forKey: "signal") as! Int, lamp.value(forKey: "level") as! Int)
lamp.setValue(41, forKey: "signal")
print(word(lamp.signal), describe(Lamp.brighter(lamp.level)), lamp.plain.rawValue)
print(street.allowed(.red).rawValue)

var counts: [Signal: Int] = [:]
for signal in [Signal.red, .green, .red, .blue] { counts[signal, default: 0] += 1 }
print(counts[.red]!, counts[.green]!, counts[.amber] == nil, counts.count)
let any: [Any] = [Signal.green, Only.one, Plain.c]
print((any[0] as? Signal).map(word) ?? "none", any[1] is Only, (any[2] as? Plain)?.rawValue ?? -1, any[0] is Plain)
print(any[2])
