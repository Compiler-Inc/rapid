import AtomicStruct

func runAtomicStruct() -> String {
    let f = flag_create(false)
    let before = flag_get(f)
    flag_set(f, true)
    let after = flag_get(f)
    flag_destroy(f)

    var r = AtomicRef()
    let initNull = ref_get(&r) == nil
    let raw = UnsafeRawPointer(bitPattern: 0x1234)
    ref_set(&r, raw)
    let readBack = ref_get(&r) == raw

    return "\(MemoryLayout<AtomicFlag>.size) \(MemoryLayout<AtomicFlag>.alignment) " +
           "\(MemoryLayout<AtomicRef>.size) \(MemoryLayout<AtomicRef>.alignment) " +
           "\(MemoryLayout<TaggedAtomic>.size) \(MemoryLayout<TaggedAtomic>.alignment) " +
           "\(before) \(after) \(initNull) \(readBack)"
}
