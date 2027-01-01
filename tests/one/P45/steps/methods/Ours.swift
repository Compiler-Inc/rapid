extension M {
  borrowing func peek() { look(m) }
  func plain() { look(m) }
  mutating func swap(_ x: consuming N) { m = x; body() }
  consuming func finish() { after() }
  mutating func replace(_ x: consuming M) { self = x; body() }
  static func through(_ x: consuming M) -> M { return x }
}
func use(_ x: consuming M, _ n: consuming N) { x.peek(); x.plain(); x.swap(n); x.finish(); after() }
func rep(_ x: consuming M, _ y: consuming M) { x.replace(y); after() }
