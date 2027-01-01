@_silgen_name("storage_raw") func raw() -> UnsafeRawPointer
@_silgen_name("storage_raw_again") func rawAgain() -> UnsafeRawPointer
@_silgen_name("storage_text") func text() -> UnsafeRawPointer
@_silgen_name("storage_text_again") func textAgain() -> UnsafeRawPointer
@_silgen_name("storage_embedded") func embedded() -> UnsafeRawPointer
@_silgen_name("storage_utf8") func utf8() -> UnsafeRawPointer
@_silgen_name("storage_empty") func empty() -> UnsafeRawPointer
@_silgen_name("storage_constant") func constant() -> UInt64
@_silgen_name("storage_swap") func swapWord(_ value: UInt64) -> UInt64
@_silgen_name("storage_aligned") func aligned() -> UInt64
@_silgen_name("storage_lazy_swap") func lazySwap(_ value: UInt64) -> UInt64

@_silgen_name("storage_visit")
public func visit(_ vector: inout SIMD2<UInt64>) -> UInt64 {
    withUnsafePointer(to: &vector) {
        precondition(Int(bitPattern: $0) & 15 == 0, "unaligned global")
    }
    let old = vector[0]
    precondition(vector[1] == old &* 3, "global vector was not preserved")
    vector[0] = old &+ 1
    vector[1] = vector[1] &+ 3
    return old
}

@MainActor private var calls = 0
@MainActor private var initializations = 0
@MainActor private var cell: UnsafeMutablePointer<UInt64>?

@_silgen_name("storage_addressor")
@MainActor public func addressor() -> UnsafeMutableRawPointer {
    calls += 1
    if let cell { return UnsafeMutableRawPointer(cell) }
    let p = UnsafeMutablePointer<UInt64>.allocate(capacity: 1)
    p.initialize(to: 7)
    cell = p
    initializations += 1
    return UnsafeMutableRawPointer(p)
}

private func bytes(_ p: UnsafeRawPointer, _ count: Int) -> [UInt8] {
    Array(UnsafeRawBufferPointer(start: p, count: count))
}

@main
enum StorageRunner {
    @MainActor static func main() {
        precondition(raw() == rawAgain() && text() == textAgain(), "duplicate literal")
        precondition(bytes(raw(), 3) == [65, 0, 66])
        precondition(embedded() != raw() && bytes(embedded(), 4) == [65, 0, 66, 0])
        precondition(bytes(utf8(), 6) == Array("π\0ø".utf8) + [0])
        precondition(bytes(text(), 5) == Array("pool".utf8) + [0])
        precondition(bytes(empty(), 1) == [0])
        let initial: UInt64 = 0x8877_6600_4433_0011
        var previous = initial
        var lazyPrevious: UInt64 = 7
        precondition(calls == 0 && initializations == 0)
        for index in UInt64(0)..<128 {
            let next = index &* 0x9e37_79b9_7f4a_7c15
            precondition(swapWord(next) == previous, "mutable initialization or write failed")
            precondition(constant() == initial, "mutable and immutable storage alias")
            precondition(aligned() == index, "zero-fill storage was reinitialized")
            precondition(lazySwap(~next) == lazyPrevious, "lost addressor storage")
            previous = next
            lazyPrevious = ~next
        }
        precondition(calls == 128 && initializations == 1)
        guard let p = cell else { preconditionFailure("addressor was bypassed") }
        precondition(p.pointee == lazyPrevious)
        p.deinitialize(count: 1)
        p.deallocate()
        cell = nil
        print("P27 string pool, static storage and addressors passed")
    }
}
