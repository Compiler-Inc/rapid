// @resultBuilder with buildOptional, buildEither, buildArray, buildPartialBlock
@resultBuilder
struct StrBuilder {
    static func buildBlock(_ parts: String...) -> String {
        parts.filter { !$0.isEmpty }.joined(separator: "|")
    }
    static func buildOptional(_ part: String?) -> String { part ?? "" }
    static func buildEither(first: String) -> String { "L(\(first))" }
    static func buildEither(second: String) -> String { "R(\(second))" }
    static func buildArray(_ parts: [String]) -> String { "[\(parts.joined(separator: ","))]" }
    static func buildLimitedAvailability(_ part: String) -> String { "A(\(part))" }
}

func render(flag: Bool, opt: Int?, count: Int, @StrBuilder body: () -> String) -> String {
    body()
}

for flag in [true, false] {
    for opt in [nil, 7] as [Int?] {
        let s = render(flag: flag, opt: opt, count: 3) {
            "start"
            if flag {
                "yes"
            } else {
                "no"
            }
            if let v = opt {
                "opt=\(v)"
            }
            for i in 0..<3 {
                "i\(i)"
            }
            "end"
        }
        print(s)
    }
}

@resultBuilder
struct SumBuilder {
    static func buildPartialBlock(first: Int) -> Int { first }
    static func buildPartialBlock(accumulated: Int, next: Int) -> Int { accumulated * 10 + next }
}
func digits(@SumBuilder _ body: () -> Int) -> Int { body() }
print("digits=\(digits { 1; 2; 3; 4; 5 })")
