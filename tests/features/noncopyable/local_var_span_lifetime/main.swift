import Foundation

func checkSpan() -> Int {
    var output = Data([1, 2, 3, 4])
    let n: Int
    if #available(visionOS 1.1, *) {
        var span = output.mutableBytes
        n = span.byteCount
        _ = span.byteCount
    } else {
        n = output.withUnsafeMutableBytes { bytes in
            let span = bytes.mutableBytes
            return span.byteCount
        }
    }
    output.append(5)
    return n + output.count
}

print(checkSpan())
