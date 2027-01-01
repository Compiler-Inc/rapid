func lend(_ c: borrowing Cell) { touch(c) }
func drop(_ c: consuming Cell) { after() }
func pass(_ c: consuming Cell) -> Cell { after(); return c }
func hold(_ c: consuming Lock) { touch(c.cell); after() }
func big(_ c: consuming Slots<N>) { after() }
func lock(_ k: Keeper) { touch(k.lock.cell) }
