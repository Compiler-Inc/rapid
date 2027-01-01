@inline(never)
func shifted(_ x: Int, _ amount: UInt) -> (Int, Int) {
    (x &<< amount, x &>> amount)
}

@inline(never)
func logical(_ x: UInt, _ amount: Int) -> (UInt, UInt) {
    (x &<< amount, x &>> amount)
}

@inline(never)
func mixed(_ x: Int64, _ y: UInt64, _ amount: Int64) -> (Int64, UInt64) {
    (x &>> UInt64(bitPattern: amount), y &>> amount)
}

@inline(never)
func narrow(_ x: Int16, _ amount: UInt) -> Int16 { x &>> amount }

@inline(never)
func generic<T: FixedWidthInteger>(_ x: T, _ amount: Int) -> T { x &<< amount }

print(shifted(-6, 1), shifted(-6, 63))
print(shifted(-6, 64), shifted(-6, UInt.max))
print(logical(3, -1), logical(7, 65))
print(logical(UInt.max, Int.min), logical(UInt.max, -65))
print(mixed(-6, UInt64.max, 1), mixed(-6, UInt64.max, -1))
print(narrow(-13, 17), generic(UInt8(3), 9))
