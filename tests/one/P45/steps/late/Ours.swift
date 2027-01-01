func late(_ c: Bool, _ a: consuming N, _ b: consuming N) { let x: N; if c { x = a } else { x = b }; look(x); after() }
func lateEat(_ c: Bool, _ a: consuming N, _ b: consuming N) { let x: N; if c { x = a } else { x = b }; eat(x); after() }
func again(_ c: Bool, _ a: consuming N, _ b: consuming N) { var x: N; x = a; if c { eat(x); x = b }; look(x) }
