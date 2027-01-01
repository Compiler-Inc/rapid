class K { var n = 0; func hit() {}; func other() {} }
func later(_ f: @escaping () -> ()) {}
func d1(_ k: K) { defer { later { k.hit() } }; later { k.other() } }
