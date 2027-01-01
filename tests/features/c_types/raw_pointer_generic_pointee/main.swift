import Dispatch
let bytes: [UInt8] = [1, 2, 3, 4, 5]
let data = bytes.withUnsafeBytes { DispatchData(bytes: $0) }
print((try? ByteCountSink().output(from: data)) ?? -1)
