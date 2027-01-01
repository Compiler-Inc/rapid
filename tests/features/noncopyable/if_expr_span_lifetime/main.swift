import Foundation

@available(macOS 26.0, *)
func pickCount(_ a: RawSpan?, _ flag: Bool) -> Int {
    let selected: RawSpan = if let a { a } else { RawSpan() }
    let viaSwitch: RawSpan = switch flag {
    case true: selected
    case false: RawSpan()
    }
    return viaSwitch.byteCount
}

if #available(macOS 26.0, *) {
    let data = Data([10, 20, 30, 40])
    let n = data.withUnsafeBytes { raw in
        let span = raw.bytes
        return pickCount(span, true) + pickCount(nil, true) + pickCount(span, false)
    }
    print(n)
} else {
    print(4)
}
