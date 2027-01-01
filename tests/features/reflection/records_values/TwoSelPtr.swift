struct U88 { var p: UnsafeMutablePointer<Int>? = nil; var r: UnsafeRawPointer? = nil; var o: OpaquePointer? = nil; var u: Unmanaged<AnyObject>? = nil; var oi: ObjectIdentifier? = nil; var st: StaticString = "s"; var ch: Unicode.Scalar = "a" }
func valuesTwoSelPtr() -> [Any] { [U88()] }
func typesTwoSelPtr() -> [Any.Type] { [U88.self] }
