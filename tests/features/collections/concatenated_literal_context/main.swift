struct Note: ExpressibleByStringInterpolation {
    let text: String
    init(stringLiteral value: String) { text = value }
}

func prepend(_ n: Int, to notes: [Note]) -> [Note] {
    CollectionOfOne("\(n)") + notes
}

func append(to notes: [Note]) -> [Note] {
    notes + CollectionOfOne("end")
}

print(append(to: prepend(42, to: ["middle"])).map { $0.text })
