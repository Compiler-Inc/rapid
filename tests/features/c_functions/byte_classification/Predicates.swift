import Foundation

func classify(_ value: Int32) -> (decimal: Bool, hexadecimal: Bool) {
    (isdigit(value) != 0, isxdigit(value) != 0)
}

func changeCase(_ uppercase: Int32, _ lowercase: Int32) -> (Int32, Int32) {
    (tolower(uppercase), toupper(lowercase))
}
