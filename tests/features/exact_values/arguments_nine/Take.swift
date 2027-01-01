func lastInt(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int) -> Int {
    return i * 10 + h
}

func lastSmall(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int8, _ j: Bool, _ k: Int16) -> Int {
    if j { return Int(i) + Int(k) }
    return 0
}

func lastText(_ a: String, _ b: String, _ c: String, _ d: String, _ e: String) -> String {
    return a + e
}

func eightAndEight(_ a: Int, _ b: Double, _ c: Int, _ d: Double, _ e: Int, _ f: Double, _ g: Int, _ h: Double,
                   _ i: Int, _ j: Double, _ k: Int, _ l: Double) -> Double {
    return l * 2 + b
}
