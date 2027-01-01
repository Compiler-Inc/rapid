struct ConsumingBox { let value: Int; init(_ value: consuming Int) { self.value = value } }
func badConsuming(_ n: borrowing Int) -> ConsumingBox { ConsumingBox(n) }
