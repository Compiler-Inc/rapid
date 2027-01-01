let samples: [String] = [
    "",
    "a",
    "12345678901234",   // 14B
    "123456789012345",  // 15B (small boundary)
    "1234567890123456", // 16B (large boundary)
    "12345678901234567",// 17B
    "café",
    "e\u{0301}",        // combining acute
    "日本語テスト",
    "🚀🎉",
    "👨‍👩‍👧‍👦",             // ZWJ family
    "🇺🇸🇯🇵"              // flags
]

for (i, s) in samples.enumerated() {
    var scalarSum: UInt32 = 0
    for sc in s.unicodeScalars { scalarSum = scalarSum &* 31 &+ sc.value }
    print("s\(i):c=\(s.count),u8=\(s.utf8.count),sc=\(s.unicodeScalars.count),h=\(scalarSum)")
}

// Equality of canonically equivalent strings
let c1 = "caf\u{00E9}"
let c2 = "cafe\u{0301}"
print("canon_eq:\(c1 == c2)")
