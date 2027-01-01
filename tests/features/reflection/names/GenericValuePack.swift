@available(macOS 26, *) struct V29<let n: Int, T> { var a: InlineArray<n, T> }
struct Pk29<each T> { var t: (repeat each T) }
func runGenericValuePack() { print(Pk29<Int, String>.self, MemoryLayout<Pk29<Int, Bool>>.size, Pk29(t: (1, "a"))) ; if #available(macOS 26, *) { print(V29<3, Int>.self, MemoryLayout<V29<3, Int>>.size) } }
