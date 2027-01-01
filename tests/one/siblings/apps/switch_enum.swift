func n(_ l: Load) -> Int { switch l { case .none: 0; case .some(let x): x; case .text(let s, let c): s.count + c } }
func run() { print(n(.none), n(.some(4)), n(.text("abc", count: 2))) }
