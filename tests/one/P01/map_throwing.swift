struct Bad: Error {}
func test(_ a: [Int], _ limit: Int) throws -> [String] {
    return try a.map { x in
        if x > limit { throw Bad() }
        return x.description
    }
}
