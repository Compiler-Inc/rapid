struct Plain {}
func needNil<T: ExpressibleByNilLiteral>(_ x: T = nil) -> T { x }
func callBad() -> Plain { needNil() }
