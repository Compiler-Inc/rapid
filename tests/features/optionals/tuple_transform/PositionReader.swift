struct PositionReader {
    typealias Position = (line: Int, column: Int)

    func position(at offset: Int) -> Position {
        (offset / 10, offset % 10)
    }

    func position(at key: String) -> Position? {
        return Int(key).flatMap(position)
    }
}
