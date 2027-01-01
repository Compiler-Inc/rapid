struct Named: ExpressibleByExtendedGraphemeClusterLiteral {
    let how: String
    init(unicodeScalarLiteral value: Unicode.Scalar) { how = "scalar \(value.value)" }
    init(extendedGraphemeClusterLiteral value: Character) { how = "cluster \(value.unicodeScalars.count)" }
}

struct Text: ExpressibleByStringLiteral {
    let how: String
    init(unicodeScalarLiteral value: Unicode.Scalar) { how = "scalar" }
    init(extendedGraphemeClusterLiteral value: Character) { how = "cluster" }
    init(stringLiteral value: String) { how = "string" }
}

func pick(_ c: Character) -> String { "character" }
func pick(_ s: String) -> String { "string" }

func kinds() {
    let a: Named = "a", b: Named = "e\u{301}", c: Named = "\u{1F1E9}\u{1F1EA}"
    print(a.how, b.how, c.how)
    let d: Text = "a", e: Text = "e\u{301}", f: Text = "ab", g: Text = "", h: Text = #"\n"#
    print(d.how, e.how, f.how, g.how, h.how)
    print(pick("a"), pick("ab"))
}

func family(_ c: Character) -> String {
    switch c {
    case "a", "\u{e4}": "letter"
    case "\u{1F468}\u{200D}\u{1F469}\u{200D}\u{1F466}": "family"
    case "\r\n": "line"
    default: "other"
    }
}

enum Mark: Character, CaseIterable { case dot = ".", line = "\n", accent = "e\u{301}" }
