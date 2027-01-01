@inline(never) func roundTrip(_ value: Sample) -> Sample { value }
var sample = Sample()
sample.head = 1
sample.middle = 2
sample.tail = 3
withUnsafeMutableBytes(of: &sample) { bytes in
    bytes[4] = 7
    bytes[8] = 8
    bytes[12] = 9
}
let copy = roundTrip(sample)
print(copy.head, copy.middle, copy.tail)
withUnsafeBytes(of: copy) { bytes in
    print(bytes.count, bytes[4], bytes[8], bytes[12])
}
