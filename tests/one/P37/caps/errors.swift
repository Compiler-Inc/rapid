struct Broken: Error {}
func fail() throws -> Int { throw Broken() }
