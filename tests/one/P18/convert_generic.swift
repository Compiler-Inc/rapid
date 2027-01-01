// The source of convert_generic.tt, for the names of the stock compiler.
func ty<E: Error>(_ f: @escaping () throws(E) -> Int) -> () throws -> Int { f }
func same<T>(_ x: T) -> T { x }
func gg<T>(_ f: @escaping (T) -> Int) -> (T) -> Int { same(f) }
