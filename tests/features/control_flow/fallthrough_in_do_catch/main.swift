enum ScanError: Error { case miss }

func scan(_ c: Character) throws {
    if c == "&" { throw ScanError.miss }
}

func classify(_ c: Character) -> Int {
    switch c {
    case "&":
        do {
            try scan(c)
            return 1
        } catch {
            fallthrough
        }
    default:
        return 2
    }
}

print(classify("&"), classify("a"))
