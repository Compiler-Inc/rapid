struct Broken: Error {}
func fail() throws(Broken) -> Int { throw Broken() }
