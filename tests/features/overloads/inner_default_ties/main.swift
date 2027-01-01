struct ShortCard {
    var count: Int
    static func make(alpha: Int = 1, beta: Int = 2, gamma: [String: String] = [:], tag: String = "") -> Self {
        ShortCard(count: 10 + gamma.count + tag.count)
    }
}

struct LongCard {
    var count: Int
    static func make(alpha: Int = 1, beta: Int = 2, path: String = "/", items: [String] = [], gamma: [String: String] = [:], tag: String = "", extra: String? = nil) -> Self {
        LongCard(count: 100 + gamma.count + tag.count)
    }
}

struct Formatter {
    static func lines(from card: ShortCard) -> [String] { ["short:\(card.count)", "end"] }
    static func lines(from card: LongCard) -> [String] { ["long:\(card.count)", "end"] }
}

func checkTrue(_ v: Bool) -> Bool { v }
func checkEq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }

print(checkTrue(Formatter.lines(from: .make(tag: "ab")).contains("short:12")))
let kept = Formatter.lines(from: .make(gamma: ["k": "v"]))
print(kept.first ?? "")
print(checkEq(Formatter.lines(from: .make()).last, "end"))
print(checkEq(Formatter.lines(from: .make(gamma: ["x": "y"])).first, "short:11"))
