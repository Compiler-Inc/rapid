@inline(never) func use<T>(_ x: T) { }
@inline(never) func arg() -> UInt8 { 1 }
@_transparent func tr(_ x: UInt8) -> UInt8 { x + 100 }
func plain(_ x: UInt8) -> UInt8 { x + 100 }
@inline(__always) func inl(_ x: UInt8) -> UInt8 { x + 100 }
let big: UInt8 = 200
func q1(_ p: UInt8, _ c: Bool) { if 1 > 2 { let x: UInt8 = 256; use(x) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q2(_ p: UInt8, _ c: Bool) { let d = false; if d { let x: UInt8 = 256; use(x) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q3(_ p: UInt8, _ c: Bool) { if !true { let x: UInt8 = 256; use(x) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q4(_ p: UInt8, _ c: Bool) { if true { } else { let x: UInt8 = 256; use(x) } }  // open, yes
func q5(_ p: UInt8, _ c: Bool) { while false { let x: UInt8 = 256; use(x) } }  // open, yes
func q6(_ p: UInt8, _ c: Bool) { if c && false { let x: UInt8 = 256; use(x) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q7(_ p: UInt8, _ c: Bool) { if false && c { let x: UInt8 = 256; use(x) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q8(_ p: UInt8, _ c: Bool) { guard false else { return }; let x: UInt8 = 256; use(x) }  // open, yes
func q9(_ p: UInt8, _ c: Bool) { guard true else { let x: UInt8 = 256; use(x); return } }  // open, yes
func q10(_ p: UInt8, _ c: Bool) { fatalError(); let x: UInt8 = 256; use(x) }  // open, yes
func q11(_ p: UInt8, _ c: Bool) { while true { }; let x: UInt8 = 256; use(x) }  // open, yes
func q12(_ p: UInt8, _ c: Bool) { use(false ? 256 as UInt8 : 1) }
func q13(_ p: UInt8, _ c: Bool) { use(true ? 1 as UInt8 : 256) }  // open, yes
func q14(_ p: UInt8, _ c: Bool) { switch false { case true: let x: UInt8 = 256; use(x); default: break } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q15(_ p: UInt8, _ c: Bool) { switch 1 { case 2: let x: UInt8 = 256; use(x); default: break } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q16(_ p: UInt8, _ c: Bool) { if 1 > 2 { use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q17(_ p: UInt8, _ c: Bool) { let d = false; if d { use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q18(_ p: UInt8, _ c: Bool) { if !true { use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q19(_ p: UInt8, _ c: Bool) { if false { let a: UInt8 = 200; use(a + 100) } }
func q20(_ p: UInt8, _ c: Bool) { if c && false { use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q21(_ p: UInt8, _ c: Bool) { guard false else { return }; use(9223372036854775807 + 1) }
func q22(_ p: UInt8, _ c: Bool) { fatalError(); use(9223372036854775807 + 1) }
func q23(_ p: UInt8, _ c: Bool) { use(false ? 9223372036854775807 + 1 : 1) }
func q24(_ p: UInt8, _ c: Bool) { for i in 0..<0 { use(i); use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q25(_ p: UInt8, _ c: Bool) { let u: Bool? = nil; if u != nil { use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q26(_ p: UInt8, _ c: Bool) { if let v = Optional<Int>.none { use(v); use(9223372036854775807 + 1) } }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q27(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a) }; a += 100; use(a) }
func q28(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; while c { use(a) }; a += 100; use(a) }
func q29(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; while c { a += 1 }; use(a) }
func q30(_ p: UInt8, _ c: Bool) { var a: UInt8 = 255; for _ in 0..<3 { a += 1 }; use(a) }
func q31(_ p: UInt8, _ c: Bool) { var a: UInt8 = 1; if c { a = 200 } else { a = 200 }; use(a + 100) }
func q32(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { a = 200 }; use(a + 100) }
func q33(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; func m() { a = 1 }; m(); use(a + 100) }
func q34(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; func m(_ x: inout UInt8) { }; m(&a); use(a + 100) }
func q35(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; withUnsafePointer(to: &a) { use($0) }; use(a + 100) }
func q36(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { use(a) }; g(); use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q37(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; let g = { use(a) }; g(); use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q38(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { a = 2 }; use(a + 100); g() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q39(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; use(a + 100); let g = { a = 2 }; g() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q40(_ p: UInt8, _ c: Bool) { let g = { () -> UInt8 in let a: UInt8 = 200; return a + 100 }; use(g()) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q41(_ p: UInt8, _ c: Bool) { let g: (UInt8) -> UInt8 = { $0 + 256 }; use(g(1)) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q42(_ p: UInt8, _ c: Bool) { var a: (UInt8, UInt8) = (200, 1); a.1 = 100; use(a.0 + a.1) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q43(_ p: UInt8, _ c: Bool) { var a: (UInt8, UInt8) = (200, 1); a.0 = 1; use(a.0 + 100) }
func q44(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 = 200; func f() { use(a + 100) } }; S().f() }
func q45(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8; init() { a = 200; use(a + 100) } }; use(S()) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q46(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8; init() { a = 200; a += 100 } }; use(S()) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q47(_ p: UInt8, _ c: Bool) { class K { var a: UInt8 = 200; init() { use(a + 100) } }; use(K()) }
func q48(_ p: UInt8, _ c: Bool) { use(tr(200)) }  // open, no: arithmetic operation '200 + 100' (on unsigned 8-bit integer type) results in an overflow
func q49(_ p: UInt8, _ c: Bool) { use(plain(200)) }
func q50(_ p: UInt8, _ c: Bool) { use(inl(200)) }
func q51(_ p: UInt8, _ c: Bool) { use(big + 100) }
func q52(_ p: UInt8, _ c: Bool) { let a = big; use(a + 100) }
func q53(_ p: UInt8, _ c: Bool) { switch 5 { case let v: use(v + 9223372036854775807) } }  // no: arithmetic operation '5 + 9223372036854775807' (on type 'Int') results in an overflow
func q54(_ p: UInt8, _ c: Bool) { let (a, b) = (200 as UInt8, 100 as UInt8); use(a + b) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q55(_ p: UInt8, _ c: Bool) { if case let a = 200 as UInt8 { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q56(_ p: UInt8, _ c: Bool) { if let a = Optional(200 as UInt8) { use(a + 100) } }
func q57(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; switch c { case true: use(a + 100); case false: break } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q58(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; do { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q59(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; for _ in 0..<2 { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q60(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; defer { use(a + 100) } }
func q61(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; lazy var b = a + 100; use(b) }
func q62(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use("\(a + 100)") }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q63(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use([a + 100]) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q64(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use(c ? a + 100 : 1) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q65(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use(c && a + 100 > 1) }  // no: arithmetic operation '200 + 100' (on unsigned 8-bit integer type) results in an overflow
func q66(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use(Optional<UInt8>.none ?? (a + 100)) }  // no: arithmetic operation '200 + 100' (on unsigned 8-bit integer type) results in an overflow
func q67(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; print(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q68(_ p: UInt8, _ c: Bool) { let a: Int = 5; use(a - 5 == 0 ? 1 : 10 / (a - 5)) }  // no: division by zero
func q69(_ p: UInt8, _ c: Bool) { let a: Int = 5; let b = a == 5 ? 0 : 1; use(10 / b) }
func q70(_ p: UInt8, _ c: Bool) { use(Int(UInt8.max) + Int.max) }
func q71(_ p: UInt8, _ c: Bool) { use(Int(200 as UInt8) + Int.max) }
func q72(_ p: UInt8, _ c: Bool) { use(Int64(1 as Int32) + Int64.max) }
func q73(_ p: UInt8, _ c: Bool) { use(Int.max - (-1)) }  // open, no: arithmetic operation '9223372036854775807 - -1' (on type 'Int') results in an overflow
func q74(_ p: UInt8, _ c: Bool) { use(Int.max * 2) }  // open, no: arithmetic operation '9223372036854775807 * 2' (on type 'Int') results in an overflow
func q75(_ p: UInt8, _ c: Bool) { use(Int.min / -1) }  // open, no: division '-9223372036854775808 / -1' results in an overflow
func q76(_ p: UInt8, _ c: Bool) { use(Int.min % -1) }  // open, no: division '-9223372036854775808 % -1' results in an overflow
func q77(_ p: UInt8, _ c: Bool) { use(Int8.min / -1) }  // open, no: division '-128 / -1' results in an overflow
func q78(_ p: UInt8, _ c: Bool) { use(UInt.max + 1) }  // open, no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt') results in an overflow
func q79(_ p: UInt8, _ c: Bool) { use(UInt.min - 1) }  // no: arithmetic operation '0 - 1' (on type 'UInt') results in an overflow
func q80(_ p: UInt8, _ c: Bool) { use(Int.max.advanced(by: 1)) }  // open, no: arithmetic operation '9223372036854775807 + 1' (on signed 64-bit integer type) results in an overflow
func q81(_ p: UInt8, _ c: Bool) { use((-1).magnitude + UInt.max) }
func q82(_ p: UInt8, _ c: Bool) { use(Int.bitWidth - 64 == 0 ? 1 : 2) }
func q83(_ p: UInt8, _ c: Bool) { use(MemoryLayout<Int>.size + Int.max) }
func q84(_ p: UInt8, _ c: Bool) { use(~0 + Int.min) }  // open, no: arithmetic operation '-1 + -9223372036854775808' (on type 'Int') results in an overflow
func q85(_ p: UInt8, _ c: Bool) { use(-1 + Int.min) }  // open, no: arithmetic operation '-1 + -9223372036854775808' (on type 'Int') results in an overflow
func q86(_ p: UInt8, _ c: Bool) { use((1 << 62) * 4) }
func q87(_ p: UInt8, _ c: Bool) { use((1 << 63) - 1) }
func q88(_ p: UInt8, _ c: Bool) { use((1 as Int8) << 7 - 1) }
func q89(_ p: UInt8, _ c: Bool) { use((3 & 1) + Int.max) }  // open, no: arithmetic operation '1 + 9223372036854775807' (on type 'Int') results in an overflow
func q90(_ p: UInt8, _ c: Bool) { use((2 | 1) + Int.max) }  // open, no: arithmetic operation '3 + 9223372036854775807' (on type 'Int') results in an overflow
func q91(_ p: UInt8, _ c: Bool) { use((2 ^ 1) + Int.max) }  // open, no: arithmetic operation '3 + 9223372036854775807' (on type 'Int') results in an overflow
func q92(_ p: UInt8, _ c: Bool) { use((7 >> 1) + Int.max) }
func q93(_ p: UInt8, _ c: Bool) { use((7 &>> 1) + Int.max) }  // open, no: arithmetic operation '3 + 9223372036854775807' (on type 'Int') results in an overflow
func q94(_ p: UInt8, _ c: Bool) { use((7 &+ 1) + Int.max) }  // open, no: arithmetic operation '8 + 9223372036854775807' (on type 'Int') results in an overflow
func q95(_ p: UInt8, _ c: Bool) { use((7 &* 1) + Int.max) }  // open, no: arithmetic operation '7 + 9223372036854775807' (on type 'Int') results in an overflow
func q96(_ p: UInt8, _ c: Bool) { use((7 % 4) + Int.max) }  // open, no: arithmetic operation '3 + 9223372036854775807' (on type 'Int') results in an overflow
func q97(_ p: UInt8, _ c: Bool) { use((7 / 4) + Int.max) }  // open, no: arithmetic operation '1 + 9223372036854775807' (on type 'Int') results in an overflow
func q98(_ p: UInt8, _ c: Bool) { use(max(1, 2) + Int.max) }
func q99(_ p: UInt8, _ c: Bool) { use(abs(-1) + Int.max) }
func q100(_ p: UInt8, _ c: Bool) { use(7.quotientAndRemainder(dividingBy: 0)) }
func q101(_ p: UInt8, _ c: Bool) { use(7.isMultiple(of: 0)) }
func q102(_ p: UInt8, _ c: Bool) { use((1...3).count + Int.max) }
func q103(_ p: UInt8, _ c: Bool) { let e: Int8 = 100; use(e + e) }  // no: arithmetic operation '100 + 100' (on type 'Int8') results in an overflow
func q104(_ p: UInt8, _ c: Bool) { let e: Int8 = 100; use(-e - e) }  // open, no: arithmetic operation '-100 - 100' (on type 'Int8') results in an overflow
func q105(_ p: UInt8, _ c: Bool) { var e: Int8 = 100; e = -e; e -= 100; use(e) }  // open, no: arithmetic operation '-100 - 100' (on type 'Int8') results in an overflow
func q106(_ p: UInt8, _ c: Bool) { var e: Int8 = 100; e.negate(); use(e - 100) }  // no: arithmetic operation '-100 - 100' (on type 'Int8') results in an overflow
func q107(_ p: UInt8, _ c: Bool) { var e: Int8 = -128; e.negate(); use(e) }  // no: arithmetic operation '0 - -128' (on signed 8-bit integer type) results in an overflow
func q108(_ p: UInt8, _ c: Bool) { var e: Int = 1; e -= Int.min; use(e) }  // open, no: arithmetic operation '1 - -9223372036854775808' (on type 'Int') results in an overflow
func q109(_ p: UInt8, _ c: Bool) { let k: UInt8 = 5 - 6; use(k) }  // no: arithmetic operation '5 - 6' (on type 'UInt8') results in an overflow
func q110(_ p: UInt8, _ c: Bool) { let k = (5 as UInt8) - 6; use(k) }  // no: arithmetic operation '5 - 6' (on type 'UInt8') results in an overflow
func q111(_ p: UInt8, _ c: Bool) { let k: UInt8 = 3 * 100; use(k) }  // no: arithmetic operation '3 * 100' (on type 'UInt8') results in an overflow
func q112(_ p: UInt8, _ c: Bool) { let k: UInt = 2 - 3 + 4; use(k) }  // no: arithmetic operation '2 - 3' (on type 'UInt') results in an overflow
func q113(_ p: UInt8, _ c: Bool) { let k: Int32 = 1 << 31; use(k) }
func q114(_ p: UInt8, _ c: Bool) { let k: Int32 = 1 << 31 - 1; use(k) }
func q115(_ p: UInt8, _ c: Bool) { let k: UInt32 = 0xFFFF_FFFF + 1; use(k) }  // no: arithmetic operation '4294967295 + 1' (on type 'UInt32') results in an overflow
func q116(_ p: UInt8, _ c: Bool) { let k: UInt8 = 1 << 8; use(k) }
func q117(_ p: UInt8, _ c: Bool) { let k: Float = 1e38 * 100; use(k) }
func q118(_ p: UInt8, _ c: Bool) { let k: Int = Int(3.7e20); use(k) }  // no: invalid conversion: '3.7e20' overflows 'Int'
func q119(_ p: UInt8, _ c: Bool) { let k = Int(-1e19); use(k) }  // no: invalid conversion: '-1e19' overflows 'Int'
func q120(_ p: UInt8, _ c: Bool) { let k = UInt(-1.0); use(k) }  // no: negative literal '-1.0' cannot be converted to 'UInt'
func q121(_ p: UInt8, _ c: Bool) { let k = UInt8(-0.5); use(k) }  // no: negative literal '-0.5' cannot be converted to 'UInt8'
func q122(_ p: UInt8, _ c: Bool) { let k = UInt8(255.9); use(k) }
func q123(_ p: UInt8, _ c: Bool) { let k = UInt8(256.0); use(k) }  // no: invalid conversion: '256.0' overflows 'UInt8'
func q124(_ p: UInt8, _ c: Bool) { let k = Int8(-128.9); use(k) }
func q125(_ p: UInt8, _ c: Bool) { let k = Int8(-129.0); use(k) }  // no: invalid conversion: '-129.0' overflows 'Int8'
func q126(_ p: UInt8, _ c: Bool) { let k = Int(9223372036854775808.0); use(k) }  // no: invalid conversion: '9223372036854775808.0' overflows 'Int'
func q127(_ p: UInt8, _ c: Bool) { let k = Int(9.3e18 as Double); use(k) }  // no: invalid conversion: '9.3e18' overflows 'Int'
func q128(_ p: UInt8, _ c: Bool) { let k = Int(9.3e18 as Float); use(k) }  // no: invalid conversion: '9.3e18' overflows 'Int'
func q129(_ p: UInt8, _ c: Bool) { let v = 9.3e18; use(Int(v)) }  // no: invalid conversion: '9.3e18' overflows 'Int'
func q130(_ p: UInt8, _ c: Bool) { let k = Int(Double.infinity); use(k) }
func q131(_ p: UInt8, _ c: Bool) { let k = Int(1.0 / 0.0); use(k) }  // no: invalid conversion: '+Inf' overflows 'Int'
func q132(_ p: UInt8, _ c: Bool) { let k = Int(Float(1e30)); use(k) }  // no: invalid conversion: '1e30' overflows 'Int'
func q133(_ p: UInt8, _ c: Bool) { let k = Int32(3000000000.0); use(k) }  // no: invalid conversion: '3000000000.0' overflows 'Int32'
func q134(_ p: UInt8, _ c: Bool) { let k = UInt64(1.9e19); use(k) }  // no: invalid conversion: '1.9e19' overflows 'UInt64'
func q135(_ p: UInt8, _ c: Bool) { let k = Int(exactly: 1e30); use(k) }  // no: invalid conversion: '1e30' overflows 'Int?'
func q137(_ p: UInt8, _ c: Bool) { let a: Double = 5; use(a / 0) }
func q138(_ p: UInt8, _ c: Bool) { let k = Double(9007199254740993 as Int); use(k) }
func q139(_ p: UInt8, _ c: Bool) { let k = Double(9007199254740993); use(k) }
func q140(_ p: UInt8, _ c: Bool) { let k = Float(16777217); use(k) }
func q141(_ p: UInt8, _ c: Bool) { let k = Float(16777217.0); use(k) }
func q142(_ p: UInt8, _ c: Bool) { let k = Float(0.1); use(k) }
func q143(_ p: UInt8, _ c: Bool) { let k: Float = 0.1; use(k) }
func q145(_ p: UInt8, _ c: Bool) { let k: Int = 07; use(k) }
func q148(_ p: UInt8, _ c: Bool) { use(Unicode.Scalar(0xD800 as UInt32)) }
func q149(_ p: UInt8, _ c: Bool) { use([1, 2, 3][5]) }
func q150(_ p: UInt8, _ c: Bool) { let a = [1, 2]; use(a[-1]) }
func q151(_ p: UInt8, _ c: Bool) { let r = 5...3; use(r) }
func q152(_ p: UInt8, _ c: Bool) { let r = 5..<3; use(r) }
func q153(_ p: UInt8, _ c: Bool) { use(Int8(127) + 1) }  // no: arithmetic operation '127 + 1' (on type 'Int8') results in an overflow
func q154(_ p: UInt8, _ c: Bool) { use(Int8(127 + 1)) }
func q155(_ p: UInt8, _ c: Bool) { use(UInt8(127 + 129)) }
func q156(_ p: UInt8, _ c: Bool) { use(UInt8(100) + UInt8(200)) }  // no: arithmetic operation '100 + 200' (on type 'UInt8') results in an overflow
func q157(_ p: UInt8, _ c: Bool) { use(UInt8(p) + 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q158(_ p: UInt8, _ c: Bool) { use(Int(p) + 9223372036854775808) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q160(_ p: UInt8, _ c: Bool) { use(-(-128) as Int8) }  // open, no: arithmetic operation '0 - -128' (on signed 8-bit integer type) results in an overflow
func q161(_ p: UInt8, _ c: Bool) { use(0 - (-128) as Int8) }  // no: arithmetic operation '0 - -128' (on type 'Int8') results in an overflow
func q162(_ p: UInt8, _ c: Bool) { use(+128 as Int8) }  // no: integer literal '128' overflows when stored into 'Int8'
func q163(_ p: UInt8, _ c: Bool) { use(+(-128) as Int8) }
