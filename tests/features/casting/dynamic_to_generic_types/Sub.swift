func asT<T, U>(_ t: T, _ u: U.Type) -> U? { t as? U }
func isT<T, U>(_ t: T, _ u: U.Type) -> Bool { t is U }
func force<T, U>(_ t: T, _ u: U.Type) -> U { t as! U }
