#if hasFeature(BuiltinModule) && $BuiltinModule && !canImport(Builtin)
import Builtin
func raw(_ value: Builtin.Int64) -> Builtin.Int64 { value }
func memory(_ value: Builtin.RawPointer) -> Builtin.RawPointer { value }
func bits(_ value: Builtin.FPIEEE64) -> Builtin.FPIEEE64 { value }
func ordinary(_ value: Int64) -> Int64 { value + 1 }
#else
#error("Expected the compiler module")
#endif
