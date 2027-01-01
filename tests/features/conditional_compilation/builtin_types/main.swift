let layouts = layoutReport()
print(layouts)

let a = WidePair(low: 0x0102030405060708, high: 0x1112131415161718)
print(a.low, a.high)
print(wideBitOps(a))

let b = WidePair(low: 0, high: 0x0000000100000000)
print(wideBitOps(b))

print(roundtripF16(3.5))
print(roundtripNative(Token(42)))
print(roundtripBridge(Token(99)))
print(acceptAnyObject(Token(7)))
print(bufferTraits())
let ptrPair = pointerRoundtrip128(123456789, 987654321)
print(ptrPair.0, ptrPair.1)
