let sample = "café"
print(sample[sample.lastCharIndex])
print(sample[sample.charIndex(at: 2)])
print(sample.utf8Offset(of: sample.utf8Pos(at: 3)))
print(sample.utf8Offset(of: sample.utf8ClampedPos(at: 99)))
print(sample.trailingCharInfo.byteLength)
let empty = ""
print(empty.lastCharIndex == empty.endIndex)
