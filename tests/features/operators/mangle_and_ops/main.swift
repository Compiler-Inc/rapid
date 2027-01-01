print(mangledNameIsPresent(Int.self), mangledIntName())
let b1 = NumBox(3)
let b2 = NumBox(nil)
print(b1.differs(3), b1.differs(4), b2.differs(3))
print(b1.differsReversed(3), b1.differsReversed(4), b2.differsReversed(3))
let xs = [10, 20, 30]
print(xs.firstDiffers(10), xs.firstDiffers(20))
print(xs.pairDiffers(10, 10), xs.pairDiffers(10, 20), xs.pairDiffers(nil, 20))
let slice: ArraySlice<UInt8> = [3]
print(appendBytesUnconstrained(slice))
print(appendBytesViaLet(slice))
print(prependBytesUnconstrained(slice))
print(equalDescriptions(42, "42"), equalDescriptions(42, "43"))
