import AtomicInline

func runAtomicInline() -> String {
  let s = atomic_state_create()
  defer { atomic_state_destroy(s) }
  atomic_state_init(s, 10, 1000, 1.5)
  var buf: [Int32] = [11, 22, 33, 44]
  let ptrOk = buf.withUnsafeMutableBufferPointer { bp in
    atomic_ptr_ops(s, bp.baseAddress!)
  }
  let flagOk = atomic_flag_ops(s)
  let countSum = atomic_count_ops(s)
  let wideSum = atomic_wide_ops(s)
  let floatSum = atomic_float_ops(s)
  let pairSum = atomic_pair_ops(s)
  let lockFree = atomic_lock_free_check(s)
  return "\(flagOk) \(countSum) \(wideSum) \(ptrOk) \(floatSum) \(pairSum) \(lockFree)"
}
