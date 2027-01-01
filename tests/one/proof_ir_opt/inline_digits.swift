@inline(never)
func parse(_ s: String) -> Int? { Int(s, radix: 10) }

@inline(never)
func parseHex(_ s: String) -> UInt32? { UInt32(s, radix: 16) }

@inline(never)
func parseLetters(_ s: String) -> Int64? { Int64(s, radix: 36) }

@inline(never)
func parseBits(_ s: String) -> Int8? { Int8(s, radix: 2) }

@inline(never)
func parseUnsigned(_ s: String) -> UInt8? { UInt8(s, radix: 10) }

for s in ["", "+", "-", "-+4", "1 2", "１", "−12", "5\n", "1_2", "10a", "0x21"] {
    precondition(parse(s) == nil)
}
precondition(parse("-0") == 0)
precondition(parse("+123456") == 123456)
precondition(parse("-7654321") == -7654321)
precondition(parse("12345678") == 12345678)
precondition(parse("123456789") == 123456789)
precondition(parse("+0000001") == 1)
for bad in ["a2345678", "1:345678", "12/45678", "123\u{0}5678", "1234;678",
            "12345+78", "123456-8", "1234567!", "-123456:", "+\t234567"] {
    precondition(parse(bad) == nil)
}
precondition(parse("-01001000") == -1001000)
precondition(parse("999999999999999") == 999999999999999)
precondition(parse("-9223372036854775808") == Int.min)
precondition(parse("9223372036854775808") == nil)
precondition(parse("00000000000000000000000045") == 45)
precondition(parseHex("aC0F") == 0xac0f)
precondition(parseHex("fFFFffFf") == UInt32.max)
precondition(parseHex("100000000") == nil)
precondition(parseHex("-0") == 0)
precondition(parseHex("-1") == nil)
precondition(parseHex("3g") == nil)
precondition(parseLetters("-zZa") == -46630)
precondition(parseLetters("0[") == nil)
precondition(parseBits("1111111") == 127)
precondition(parseBits("-101010") == -42)
precondition(parseBits("-10000000") == -128)
precondition(parseBits("10000000") == nil)
precondition(parseBits("10002") == nil)
precondition(parseUnsigned("255") == 255)
precondition(parseUnsigned("256") == nil)
