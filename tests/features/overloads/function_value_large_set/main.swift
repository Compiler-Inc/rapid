func score(_ x: Int) -> Int { x + 1 }
func score(_ x: UInt) -> Int { 2 }
func score(_ x: Int8) -> Int { 3 }
func score(_ x: Int16) -> Int { 4 }
func score(_ x: Int32) -> Int { 5 }
func score(_ x: UInt8) -> Int { 6 }
func score(_ x: UInt16) -> Int { 7 }
func score(_ x: UInt32) -> Int { 8 }
func score(_ x: Bool) -> Int { x ? 9 : 0 }

let number: (Int) -> Int = score
let flag: (Bool) -> Int = score
print(number(40), flag(true))
