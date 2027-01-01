@_silgen_name("debug_probe_describe") public func debugProbeDescribe(_ at: UnsafeRawPointer, _ type: Any.Type, _ out: UnsafeMutablePointer<CChar>, _ size: Int) {
  func read<T>(_ t: T.Type) -> String { String(reflecting: at.assumingMemoryBound(to: t).pointee) }
  let text = Array(_openExistential(type, do: read).utf8.prefix(size - 1))
  for (i, b) in text.enumerated() { out[i] = CChar(bitPattern: b) }
  out[text.count] = 0
}
