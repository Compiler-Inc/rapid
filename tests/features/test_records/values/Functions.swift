func plusOne(_ a: Int32) -> Int32 { a + 1 }
@section("__DATA,__functions") @used let named: @convention(c) (Int32) -> Int32 = plusOne
@section("__DATA,__functions") @used let written: @convention(c) (Int32) -> Int32 = { $0 * 10 }
@section("__DATA,__thick") @used let swift: @Sendable (Int32) -> Int32 = { $0 - 3 }
let table: (Int32, @convention(c) (Int32) -> Int32) = (4, { $0 + 100 })
let plain: (name: String, run: @convention(c) (Int32) -> Int32) = ("plain", plusOne)
