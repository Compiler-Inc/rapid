import struct KeyKit.EntryKey
import typealias KeyKit.EntryMap

let sample: EntryMap = [EntryKey("k"): "v"]
let out = flatten(sample)
print(out["k"] ?? "")
