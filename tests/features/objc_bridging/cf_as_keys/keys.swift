import CoreFoundation
import CoreGraphics

func lengths(_ words: [CFString]) -> [CFString: Int] {
    var out: [CFString: Int] = [:]
    for w in words { out[w] = CFStringGetLength(w) }
    return out
}

func distinct(_ words: [CFString]) -> Int { Set(words).count }

func same(_ a: CFString, _ b: CFString) -> Bool { a == b }

struct Label: Hashable {
    var text: CFString
    var size: Int
}
