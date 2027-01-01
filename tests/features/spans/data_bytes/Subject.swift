import Foundation

@inline(never)
func inspectBytes(_ data: Data) -> String {
    let span = data.bytes
    let count = span.byteCount
    if count == 0 { return "0:" }
    var parts: [String] = []
    for i in 0..<count {
        parts.append("\(span.load(fromByteOffset: i, as: UInt8.self))")
    }
    return "\(count):" + parts.joined(separator: ",")
}

struct Holder {
    let payload: Data
}
