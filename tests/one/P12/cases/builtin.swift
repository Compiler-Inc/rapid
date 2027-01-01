// library
func plus(_ a: Builtin.Int64) -> Builtin.Int64 { return Builtin.add_Int64(a, a) }
func fetch(_ p: Builtin.RawPointer) -> Int { return Builtin.loadRaw(p) }
