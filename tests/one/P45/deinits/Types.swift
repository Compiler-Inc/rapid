struct D: ~Copyable { let r: R; let n: Int; let m: N; deinit { body(); number(n); look(m) } }
struct Eater: ~Copyable { let m: N; let k: N; deinit { eat(m); body() } }
struct Early: ~Copyable { let on: Bool; let m: N; deinit { if on { body(); return }; after() } }
struct Holder: ~Copyable { var d: D; let r: R }
func drop(_ d: consuming D) { after() }
func dropHolder(_ d: consuming Holder) { after() }
struct Token: ~Copyable { deinit { body() } }
struct Num: ~Copyable { let n: Int; deinit { number(n) } }
struct Both: ~Copyable { var t: Token; var n: Num; deinit { after() } }
func dropBoth(_ b: consuming Both, _ t: consuming Token, _ n: consuming Num) { after() }
