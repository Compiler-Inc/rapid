import CoreGraphics

func lists(_ n: Int, _ d: Double, _ g: CGFloat, _ dog: Dog, _ below: Derived) {
    print("maybe", maybe([n]), maybe([1]), maybe([n, 2]), maybe([nil, n]))
    print("hashed", hashed([n]), hashed(["a", n]), hashed([1]))
    print("named", named([dog]), named([dog, Dog()]), named([dog, 1]))
    print("based", based([below]), based([below, Base()]))
    print("number", number([d]), number([g]), number([1.5]), number([d, d]))
    print("whole", whole([1]), whole([1, 2.5]), whole([n]))
    print("unique", unique([n]), unique(["a", 1]))
    print("mixed", mixed([1], "x"), mixed([n], "x"))
    print("wrapped", wrapped([n]))
    print("nested", nested([[n]]), nested([[n], [nil]]))
}

func tables(_ n: Int, _ s: String, _ dog: Dog) {
    print("table", table([s: n]), table(["a": 1]), table([s: n, "b": s]))
    print("keyed", keyed([s: n]), keyed(["a": 1]))
    print("values", values([s: n]), values([s: nil]), values(["a": 1]))
    print("pairs", pairs([s: dog]), pairs([s: nil]))
}
