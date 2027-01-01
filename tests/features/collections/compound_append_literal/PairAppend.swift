public protocol Tag {}

public struct IntTag: Tag {
    public var n: Int
    public init(_ n: Int) { self.n = n }
}

public struct Opt {
    public var name: String
    public var short: String?
    public var tag: any Tag
    public init(name: String, short: String?, tag: any Tag) {
        self.name = name
        self.short = short
        self.tag = tag
    }
}

public func appendPairs(_ a: String, _ b: Int) -> [(String, Int)] {
    var r = [(a, b)]
    r += [(a, b)]
    return r
}

public func appendContents(_ a: String, _ b: Int) -> [(String, Int)] {
    var r = [(a, b)]
    r.append(contentsOf: [(a, b)])
    return r
}

public func appendExistential(_ opts: [Opt]) -> [(String, any Tag)] {
    opts.flatMap { o -> [(String, any Tag)] in
        var r = [(o.name, o.tag)]
        if let s = o.short {
            r += [(s, o.tag)]
        }
        return r
    }
}

public func appendTernary(_ flag: Bool, _ a: String, _ b: String, _ n: Int) -> [(String, Int)] {
    var r = [(a, n)]
    r += [flag ? (a, n) : (b, n)]
    return r
}
