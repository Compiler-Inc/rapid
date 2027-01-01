extension Character {
    static let low = "0".first!
    static let high = "9".first!
    static let a = "a".first!
    static let f = "f".first!

    var isAsciiDigit: Bool {
        (.low ... .high).contains(self)
    }

    var isBeforeF: Bool {
        (.a ..< .f).contains(self)
    }
}

print(Character("5").isAsciiDigit, Character("z").isAsciiDigit, Character("c").isBeforeF, Character("f").isBeforeF)
