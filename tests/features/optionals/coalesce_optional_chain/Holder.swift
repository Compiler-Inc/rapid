class Box {
    let tag: Int
    init(_ tag: Int) { self.tag = tag }
}

class Holder {
    lazy var fallback: Box = Box(9)
    var current: Box?
    func activeTag() -> Int? {
        return (self.current ?? self.fallback)?.tag
    }
    func chainTag(a: Box?, b: Box, c: Box) -> Int? {
        return (a ?? b ?? c)?.tag
    }
    func bothNonOpt(a: Box, b: Box) -> Int? {
        return (a ?? b)?.tag
    }
}
