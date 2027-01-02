// UTF-8 grapheme clusters, combining marks, flags, ZWJ emoji, scalar views, slicing
let s = "e\u{0301}👨‍👩‍👧‍👦🇺🇸a\u{0300}\u{0301}Z"
print("count=\(s.count) utf8=\(s.utf8.count) scalars=\(s.unicodeScalars.count)")
print("eq=\("e\u{0301}" == "\u{00E9}")")
let chars = Array(s)
print("chars=\(chars.count) firstEq=\(chars[0] == "\u{00E9}") last=\(chars.last!)")
let sub = s.dropFirst().dropLast()
print("subCount=\(sub.count)")
let r = String(s.reversed())
print("revEq=\(String(r.reversed()) == s)")
let cmp = "a\u{0301}" < "b" && "a" < "a\u{0301}"
print("cmp=\(cmp)")
// Dictionary lookup with canonically equivalent keys
var dict: [String: Int] = ["caf\u{00E9}": 42]
print("dict=\(dict["cafe\u{0301}"] ?? -1)")
dict["cafe\u{0301}"] = 99
print("dict2=\(dict.count),\(dict["caf\u{00E9}"] ?? -1)")
// Embedded NUL
let nul = "ab\0cd\0e"
print("nul=\(nul.count),\(nul.utf8.count)")
