import CoreFoundation
import CoreGraphics

protocol Named { var label: String { get } }

extension CGColorSpace: Named { var label: String { "space" } }

extension CFString: Named { var label: String { "text" } }

func labels(_ all: [any Named]) -> [String] {
    var out: [String] = []
    for n in all { out.append(n.label) }
    return out
}

func isString(_ type: Any.Type) -> Bool { type == CFString.self }

func strings(_ all: [Any.Type]) -> Int {
    var n = 0
    for t in all where ObjectIdentifier(t) == ObjectIdentifier(CFString.self) { n += 1 }
    return n
}
