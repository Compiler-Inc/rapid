enum Word: Equatable {
    case `let`
    case `var`
    case `inout`
    case `is`
    case `class`
    case other
}

struct Matcher: Equatable {
    let word: Word
    init(_ word: Word) { self.word = word }

    static func ~= (lhs: Matcher, rhs: Word) -> Bool {
        return lhs.word == rhs
    }
}

func classify(_ w: Word) -> String {
    switch w {
    case Matcher(.let):
        return "let"
    case Matcher(.var):
        return "var"
    case Matcher(.inout):
        return "inout"
    case Matcher(.is):
        return "is"
    case Matcher(.class):
        return "class"
    default:
        return "other"
    }
}

enum Holder {
    case pair(Word, Int)
    case named(word: Word, count: Int)
}

func unpack(_ h: Holder) -> String {
    switch h {
    case .pair(.let, let n):
        return "let:\(n)"
    case .pair(let w, var n):
        n += 1
        return "\(classify(w)):\(n)"
    case .named(word: .var, count: let c):
        return "named-var:\(c)"
    case .named(word: let w, count: let c):
        return "named-\(classify(w)):\(c)"
    }
}

func run() {
    for w in [Word.let, .var, .inout, .is, .class, .other] {
        print(classify(w))
    }
    print(unpack(.pair(.let, 4)))
    print(unpack(.pair(.inout, 9)))
    print(unpack(.named(word: .var, count: 2)))
    print(unpack(.named(word: .is, count: 5)))

}
