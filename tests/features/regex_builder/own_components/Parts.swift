import RegexBuilder
struct Word: RegexComponent { var regex: Regex<Substring> { /[a-z]+/ } }
struct Twice: CustomConsumingRegexComponent {
    typealias RegexOutput = Int
    func consuming(_ s: String, startingAt i: String.Index, in b: Range<String.Index>) throws -> (upperBound: String.Index, output: Int)? {
        guard i < b.upperBound, let n = s[i].wholeNumberValue else { return nil }; return (s.index(after: i), n * 2)
    }
}
func b3() {
    let r = Regex { Word(); Capture(Twice()); /(\d)x/; CharacterClass("a"..."f", .digit); One(.any) }
    if let m = "ab34xc!".wholeMatch(of: r) { print(m.output) }
}
