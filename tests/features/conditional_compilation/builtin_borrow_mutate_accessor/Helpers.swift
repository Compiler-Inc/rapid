import Builtin

var deinits = 0

final class Boxed {
  var value: Int
  init(_ value: Int) { self.value = value }
  deinit { deinits += 1 }
}

struct TrackedNC: ~Copyable {
  var value: Int
  var tag: Int
  deinit { deinits += 1 }
}

struct ConstPtr<Pointee: ~Copyable> {
  var _rawValue: Builtin.RawPointer
  var _pointee: Pointee {
    @_unsafeSelfDependentResult
    borrow {
      Builtin.borrowAt(self._rawValue)
    }
  }
}

struct MutPtr<Pointee: ~Copyable> {
  var _rawValue: Builtin.RawPointer
  var _pointee: Pointee {
    @_unsafeSelfDependentResult
    borrow {
      Builtin.borrowAt(self._rawValue)
    }
    @_unsafeSelfDependentResult
    nonmutating mutate {
      unsafe &UnsafeMutablePointer<Pointee>(self._rawValue).pointee
    }
  }
}

func borrowConst<T: ~Copyable>(_ p: ConstPtr<T>, _ body: (borrowing T) -> Int) -> Int {
  return body(p._pointee)
}

func mutateAndBorrow<T: ~Copyable>(_ p: MutPtr<T>, _ edit: (inout T) -> Void, _ read: (borrowing T) -> Int) -> Int {
  edit(&p._pointee)
  return read(p._pointee)
}
