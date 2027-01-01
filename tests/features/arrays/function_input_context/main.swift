enum Side { case left, right }
func draw() throws {
    func size(of side: Side, with text: String, extras: [Int]) throws -> Int? {
        text.count + extras.count + (side == .left ? 1 : 2)
    }
    let result = try [(.left, "A", []), (.right, "B", [2])].compactMap(size)
    print(result)
}
try draw()

func isLeft(_ side: Side) -> Bool { side == .left }
print([.right, .left].map(isLeft))
