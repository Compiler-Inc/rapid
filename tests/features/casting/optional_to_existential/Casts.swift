// Optional has conformances of its own. Where the whole value fits, its nil is a value of the wanted type.

struct Plain { var a = 1 }

func equatable(_ x: Int?) -> String { "\(x is any Equatable) \(String(reflecting: x as? any Equatable))" }
func notEquatable(_ x: Plain?) -> String { "\(x is any Equatable) \(String(reflecting: x as? any Equatable))" }
func debug(_ x: Plain?) -> String { "\(x is any CustomDebugStringConvertible) \(String(reflecting: x as? any CustomDebugStringConvertible))" }
func string(_ x: Int?) -> String { "\(x is any CustomStringConvertible) \(String(reflecting: x as? any CustomStringConvertible))" }
func hashable(_ x: Int?) -> String { "\(x is AnyHashable) \(String(reflecting: x as? AnyHashable))" }
func notHashable(_ x: Plain?) -> String { "\(x is AnyHashable) \(String(reflecting: x as? AnyHashable))" }
func whole(_ x: Int?) -> String { "\(x is Any) \(String(reflecting: x as? Any))" }
func genericEquatable<T: Equatable>(_ x: T?) -> Bool { x is any Equatable }
func generic<T>(_ x: T?) -> Bool { x is any Equatable }
