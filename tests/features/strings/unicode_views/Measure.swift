struct Measure {
    let characters: Int
    let scalars: Int
    let utf16: Int
    let utf8: Int

    init(_ text: String) {
        characters = text.count
        scalars = text.unicodeScalars.count
        utf16 = text.utf16.count
        utf8 = text.utf8.count
    }

    var line: String { "\(characters) \(scalars) \(utf16) \(utf8)" }
}

let decomposed = "cafe\u{301}"
let composed = "caf\u{E9}"
let flag = "\u{1F1F3}\u{1F1F4}"
let family = "\u{1F469}\u{200D}\u{1F52C}"
