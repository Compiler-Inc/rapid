let ints = UnsafeMutablePointer<Int>.allocate(capacity: 2)
ints.initialize(to: 42)
(ints + 1).initialize(to: 99)
prefetchAll(UnsafePointer(ints))
prefetchNull()
print(borrowInt(UnsafePointer(ints)), borrowInt(UnsafePointer(ints + 1)))
ints.pointee = 123
print(borrowInt(UnsafePointer(ints)))
ints.deinitialize(count: 2)
ints.deallocate()

globalDeinits = 0
let boxes = UnsafeMutablePointer<Boxed>.allocate(capacity: 1)
boxes.initialize(to: Boxed(77))
print(borrowClass(UnsafePointer(boxes)), globalDeinits)
boxes.deinitialize(count: 1)
boxes.deallocate()
print(globalDeinits)

globalDeinits = 0
let ncs = UnsafeMutablePointer<TrackedNC>.allocate(capacity: 1)
ncs.initialize(to: TrackedNC(value: 31, tag: 11))
let sum1 = withBorrowedNC(UnsafePointer(ncs)) { nc in nc.value + nc.tag }
print(sum1, globalDeinits)
let sum2 = withBorrowedGeneric(UnsafePointer(ncs)) { (nc: borrowing TrackedNC) in nc.value - nc.tag }
print(sum2, globalDeinits)
ncs.deinitialize(count: 1)
ncs.deallocate()
print(globalDeinits)
