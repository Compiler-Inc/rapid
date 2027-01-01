struct F17: ~Copyable { var a = 1; let b = "x" }
final class H17 { var f = F17(); var o = 2 }
func runNoncopyFields() { print(MemoryLayout<F17>.size, F17.self); let h = H17(); print(Mirror(reflecting: h).children.map { $0.label! }) }
