// Slices of buffers in memory: their layout depends on what the index of the buffer is.
func middle(_ n: Int) -> [UInt8] {
    withUnsafeTemporaryAllocation(of: UInt8.self, capacity: n) { buffer in
        for i in 0..<n { buffer[i] = UInt8(i) }
        func part(_ r: Range<Int>) -> UnsafeMutableBufferPointer<UInt8> {
            UnsafeMutableBufferPointer(rebasing: buffer[r.lowerBound..<r.upperBound])
        }
        let some = part(1..<3)
        return [UInt8](unsafeUninitializedCapacity: some.count + 1) { new, count in
            new[0] = 77
            UnsafeMutableRawBufferPointer(UnsafeMutableBufferPointer(rebasing: new[1...]))
                .copyMemory(from: UnsafeRawBufferPointer(some))
            count = some.count + 1
        }
    }
}

func first<T: BitwiseCopyable>(_ values: [T], _ n: Int) -> [T] {
    values.withUnsafeBufferPointer { Array($0[..<n]) }
}
