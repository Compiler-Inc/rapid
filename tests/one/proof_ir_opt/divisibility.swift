// Keep the comparison at a fixed divisor and compute the reference
// through a call with a dynamic divisor. Include both signed extremes.
@inline(never)
func divides(_ x: Int, _ d: Int) -> Bool { x % d == 0 }

@inline(never)
func checkSigned(_ x: Int) {
    precondition((x % 7 == 0) == divides(x, 7))
    precondition((0 != x % -9) != divides(x, -9))
    precondition((x % -16 == 0) == divides(x, -16))
    precondition((x % Int.min == 0) == divides(x, Int.min))
    precondition((x % Int.max == 0) == divides(x, Int.max))
    let r = x % 11
    if r != 0 { precondition(r == x - (x / 11) * 11) }
}

@inline(never)
func checkUnsigned(_ x: UInt32) -> Bool { x % 5 != 0 && 0 == x % 8 }

@inline(never)
func checkNarrow(_ x: Int32) -> Bool { x % -3 == 0 }

@inline(never)
func checkWide(_ x: UInt64) -> Bool { x % 17 == 0 }

for x in [Int.min, Int.min + 1, -63, -16, -1, 0, 1, 16, 63, Int.max - 1, Int.max] {
    checkSigned(x)
}
precondition(!checkUnsigned(0) && !checkUnsigned(40) && checkUnsigned(UInt32.max - 7))
precondition(!checkNarrow(Int32.min) && checkNarrow(Int32.min + 2))
precondition(checkWide(0) && checkWide(UInt64.max) && !checkWide(UInt64.max - 1))
