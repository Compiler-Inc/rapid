import typealias KeyKit.EntryMap
import struct KeyKit.EntryKey

public extension EntryMap {
    var plainPairs: [String: String] {
        var out: [String: String] = [:]
        for (k, v) in self {
            out[k.text] = v
        }
        return out
    }
}
