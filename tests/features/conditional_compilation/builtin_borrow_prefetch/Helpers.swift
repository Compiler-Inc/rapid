import Builtin

var globalDeinits = 0

final class Boxed {
  var value: Int
  init(_ value: Int) { self.value = value }
  deinit { globalDeinits += 1 }
}

struct TrackedNC: ~Copyable {
  var value: Int
  var tag: Int
  deinit { globalDeinits += 1 }
}

func borrowInt(_ ptr: UnsafePointer<Int>) -> Int {
  let v: Int = Builtin.borrowAt(ptr._rawValue)
  return v
}

func borrowClass(_ ptr: UnsafePointer<Boxed>) -> Int {
  let b: Boxed = Builtin.borrowAt(ptr._rawValue)
  return b.value
}

func withBorrowedNC(_ ptr: UnsafePointer<TrackedNC>, _ body: (borrowing TrackedNC) -> Int) -> Int {
  return body(Builtin.borrowAt(ptr._rawValue))
}

func withBorrowedGeneric<T: ~Copyable>(_ ptr: UnsafePointer<T>, _ body: (borrowing T) -> Int) -> Int {
  return body(Builtin.borrowAt(ptr._rawValue))
}

func prefetchAll(_ ptr: UnsafePointer<Int>) {
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(0)._value, Int32(3)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(0)._value, Int32(0)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(0)._value, Int32(2)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(0)._value, Int32(1)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(1)._value, Int32(3)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(1)._value, Int32(0)._value, Int32(1)._value)
  Builtin.int_prefetch_RawPointer(ptr._rawValue, Int32(0)._value, Int32(3)._value, Int32(0)._value)
}

func prefetchNull() {
  let zero: Builtin.RawPointer = Builtin.inttoptr_Int64(Int64(0)._value)
  Builtin.int_prefetch_RawPointer(zero, Int32(0)._value, Int32(3)._value, Int32(1)._value)
}
