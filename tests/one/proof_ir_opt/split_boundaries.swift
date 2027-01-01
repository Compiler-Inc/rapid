// Check the content, original indices and lifetime of every returned slice.
@inline(never)
func divide(_ source: String, _ separator: Character, _ limit: Int, _ omit: Bool) -> [Substring] {
    source.split(separator: separator, maxSplits: limit, omittingEmptySubsequences: omit)
}

@inline(never)
func divideSlice(_ source: Substring, _ separator: Character, _ limit: Int, _ omit: Bool) -> [Substring] {
    source.split(separator: separator, maxSplits: limit, omittingEmptySubsequences: omit)
}

func verify(_ pieces: [Substring], _ reference: [Substring]) {
    precondition(pieces.count == reference.count)
    for i in pieces.indices {
        precondition(pieces[i] == reference[i])
        precondition(pieces[i].base == reference[i].base)
        precondition(pieces[i].startIndex == reference[i].startIndex)
        precondition(pieces[i].endIndex == reference[i].endIndex)
    }
}

let separators: [Character] = ["|", " ", "\r", "\n", "\r\n", "\0", "é", "💠"]
let inputs = ["", "a", "||||", "||0|1||2|||3|4||||", "a\r\n\r\nb\r\nc\r\nd\r\ne\r\n",
              "a\nb\rc\r\nab\n\rab\r\n\n\r", "|left|mid||right|\0inside\0",
              "a|\u{301}b|café|💠|e\u{301}|ß"]
for input in inputs {
    let prefix = "a prefix that stays in the base|"
    let suffix = "|and a suffix"
    let padded = prefix + input + suffix
    let slice = padded.dropFirst(prefix.count).dropLast(suffix.count)
    for separator in separators {
        for maximum in [0, 1, 2, 4, Int.max] {
            for omit in [true, false] {
                let parts = input.split(maxSplits: maximum, omittingEmptySubsequences: omit) { $0 == separator }
                verify(divide(input, separator, maximum, omit), parts)
                let middle = slice.split(maxSplits: maximum, omittingEmptySubsequences: omit) { $0 == separator }
                verify(divideSlice(slice, separator, maximum, omit), middle)
            }
        }
    }
}

// A slice can start inside a CR LF pair at a valid scalar boundary.
let crlf = "one\r\ntwo\r\nthree\r\nfour"
let partial = crlf[crlf.utf8.index(crlf.startIndex, offsetBy: 4)...]
verify(divideSlice(partial, "\r\n", 2, false),
       partial.split(maxSplits: 2, omittingEmptySubsequences: false) { $0 == "\r\n" })
