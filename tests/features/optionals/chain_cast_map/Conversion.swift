enum Missing: Error { case value }

func readNumber(_ value: Int64?) throws -> Any? {
    if value == -1 { throw Missing.value }
    if value == 0 { return "zero" }
    return value
}

func narrow(_ value: Int64?) -> Int32? {
    (try? readNumber(value) as? Int64)?.map(Int32.init)
}

func readList() throws -> Any { [1, 2, 3] }
func doubled() -> [Int] {
    (try? readList() as? [Int])?.map { $0 * 2 } ?? []
}
