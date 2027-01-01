func probe(_ pointer: UnsafeRawPointer?) -> Bool { pointer == nil }

func check(_ bits: UInt) {
    print(probe(UnsafePointer(bitPattern: bits)))
    print(probe(UnsafeMutablePointer(bitPattern: bits)))
}
check(0)
check(1)
let typed = UnsafePointer<UInt8>(bitPattern: 1)
print(probe(typed), typed == UnsafePointer<UInt8>(bitPattern: 1))
