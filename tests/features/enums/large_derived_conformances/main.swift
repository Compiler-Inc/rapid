// Plain64: verify all pairs ==, <, and Set uniqueness
let allPlain = Plain64.allCases
var plainEq = 0
var plainLt = 0
for i in 0..<allPlain.count {
    for j in 0..<allPlain.count {
        if allPlain[i] == allPlain[j] { plainEq += 1 }
        if allPlain[i] < allPlain[j] { plainLt += 1 }
        assert((allPlain[i] == allPlain[j]) == (i == j))
        assert((allPlain[i] < allPlain[j]) == (i < j))
    }
}
print("plain:", allPlain.count, plainEq, plainLt, Set(allPlain).count)

// Mixed64: empty cases before, between, and after payload cases
let mixed: [Mixed64] = [
    .e00,
    .pInt(1),
    .pInt(2),
    .e02,
    .e07,
    .pStr("alpha"),
    .pStr("beta"),
    .e09,
    .e15,
    .pPair(1, "a"),
    .pPair(1, "b"),
    .pPair(2, "a"),
    .e17,
    .e31,
    .e32,
    .e62,
    .e63,
]
var mixedEq = 0
var mixedLt = 0
for i in 0..<mixed.count {
    for j in 0..<mixed.count {
        if mixed[i] == mixed[j] { mixedEq += 1 }
        if mixed[i] < mixed[j] { mixedLt += 1 }
        assert((mixed[i] == mixed[j]) == (i == j))
        assert((mixed[i] < mixed[j]) == (i < j))
    }
}
print("mixed:", mixed.count, mixedEq, mixedLt, Set(mixed).count)
print("mixed sorted ok:", mixed.reversed().sorted() == mixed)

// SinglePayloadInt64
let spInt: [SinglePayloadInt64] = [.value(-10), .value(0), .value(99), .e01, .e02, .e31, .e62, .e63]
var spIntEq = 0
var spIntLt = 0
for i in 0..<spInt.count {
    for j in 0..<spInt.count {
        if spInt[i] == spInt[j] { spIntEq += 1 }
        if spInt[i] < spInt[j] { spIntLt += 1 }
        assert((spInt[i] == spInt[j]) == (i == j))
        assert((spInt[i] < spInt[j]) == (i < j))
    }
}
print("spInt:", spInt.count, spIntEq, spIntLt, Set(spInt).count)

// SinglePayloadStr64 (extra inhabitants + empty before payload)
let spStr: [SinglePayloadStr64] = [.e00, .e01, .e07, .text(""), .text("abc"), .text("xyz"), .e09, .e32, .e63]
var spStrEq = 0
var spStrLt = 0
for i in 0..<spStr.count {
    for j in 0..<spStr.count {
        if spStr[i] == spStr[j] { spStrEq += 1 }
        if spStr[i] < spStr[j] { spStrLt += 1 }
        assert((spStr[i] == spStr[j]) == (i == j))
        assert((spStr[i] < spStr[j]) == (i < j))
    }
}
print("spStr:", spStr.count, spStrEq, spStrLt, Set(spStr).count)

// SingleCase
print("single:", SingleCase.only == .only, SingleCase.only < .only, Set([SingleCase.only]).count)

// Empty enum
print("empty:", ([] as [Empty]) == [])

// RawSparse & RawStr
print("rawInt:", RawSparse.first == .first, RawSparse.first == .second, RawSparse(rawValue: -5) == .second, Set([RawSparse.first, .second, .third]).count)
print("rawStr:", RawStr.zebra == .zebra, RawStr.zebra == .alpha, RawStr(rawValue: "middle") == .middle, Set([RawStr.zebra, .alpha, .middle]).count)

// ObjCSparse
print("objc:", ObjCSparse.a == .a, ObjCSparse.a == .b, ObjCSparse(rawValue: 42) == .c, Set([ObjCSparse.a, .b, .c]).count)

// Indirect recursive enum
let t1: Tree = .node(.leaf(1), .empty)
let t2: Tree = .node(.leaf(1), .empty)
let t3: Tree = .node(.leaf(2), .empty)
print("tree:", t1 == t2, t1 == t3, Set([t1, t2, t3]).count)
