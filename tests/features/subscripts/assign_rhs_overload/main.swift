let ptr = UnsafeMutablePointer<UInt64>.allocate(capacity: 2)
defer { ptr.deallocate() }
ptr.initialize(repeating: 0, count: 2)
ptr.storeValue(UInt32(1), Wrapped(raw: 99))
let out: Wrapped = ptr[1]
print(out.raw)
