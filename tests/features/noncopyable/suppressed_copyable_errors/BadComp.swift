protocol AnyProto: ~Copyable {}
struct CompUnique: AnyProto & ~Copyable {}
func badComp(_ x: CompUnique) {}
