func count(_ ptr: UnsafePointer<Buffer>) -> Int32 {
    ptr.pointee.count
}
var buffer = Buffer()
buffer.count = 42
print(count(&buffer))
print(MemoryLayout<Buffer>.size, MemoryLayout<Buffer>.alignment)
print(MemoryLayout<Slot>.size, MemoryLayout<Slot>.alignment)
