func twice(_ x: consuming N) { eat(x); eat(x) }
func lent(_ x: borrowing N) { eat(x) }
func lost(_ x: inout N) { eat(x) }
func part(_ x: consuming Bare) { eat(x.m) }
func field(_ x: Keeper) { eat(x.m) }
func loops(_ x: consuming N, _ go: () -> Bool) { while go() { eat(x) } }
func double(_ x: borrowing N) -> N { return copy x }
func fromField(_ x: Keeper) -> R { return consume x.r }
func afterConsume(_ x: consuming R) -> R { hold(consume x); return x }
