extension StringProtocol {
    var lastCharIndex: Index {
        guard !isEmpty else { return endIndex }
        return index(before: endIndex)
    }

    func charIndex(at offset: Int) -> Index {
        self.index(self.startIndex, offsetBy: offset)
    }

    func utf8Pos(at offset: Int) -> Index {
        self.utf8.index(startIndex, offsetBy: offset)
    }

    func utf8ClampedPos(at offset: Int) -> Index {
        self.utf8.index(startIndex, offsetBy: offset, limitedBy: endIndex) ?? endIndex
    }

    func utf8Offset(of index: Index) -> Int {
        self.utf8.distance(from: startIndex, to: index)
    }

    var trailingCharInfo: (index: Index, byteLength: Int) {
        let i = lastCharIndex
        let len = utf8.distance(from: i, to: endIndex)
        return (i, len)
    }
}
