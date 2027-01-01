final class G: Holder<Int> { init(n: Int) { super.init(n) }; override func get() -> Int { super.get() + 1 } }
func run() { let h: Holder<Int> = G(n: 4); print(h.get(), h.item) }
