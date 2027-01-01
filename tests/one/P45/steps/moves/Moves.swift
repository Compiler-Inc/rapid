// Compiled by us: who destroys what, and when. The types and the functions that print are in main.swift.
func branch(_ c: Bool, _ x: consuming N) { if c { eat(x) } else { look(x) }; after() }
func onOnePath(_ c: Bool, _ x: consuming N) { if c { eat(x) }; after(); end() }
func early(_ c: Bool, _ x: consuming N) { if c { eat(x); gone(); return }; mid(); look(x); end() }
func parts(_ p: consuming Pair) { look(p.a); eat(p.a); after() }
func partOnOnePath(_ c: Bool, _ p: consuming Pair) { if c { eat(p.b) }; after() }
func again(_ x: inout N, _ y: consuming N) { eat(x); between(); x = y; look(x) }
func give(_ x: consuming N) -> N { give(); return x }
func untouched(_ x: consuming N) { untouched() }
func untouchedPair(_ p: consuming Pair) { pair() }
func maybe(_ x: consuming N?) { maybe() }
func choose(_ e: consuming Choice) { choice() }
func taken(_ x: consuming R) -> R { taken(); return consume x }
func forward(_ x: consuming R) { hold(consume x); after() }
func copied(_ x: R) -> R { return copy x }
