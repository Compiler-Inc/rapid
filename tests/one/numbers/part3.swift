@inline(never) func use<T>(_ x: T) { }
@inline(never) func arg() -> UInt8 { 1 }
@_transparent func tr(_ x: UInt8) -> UInt8 { x + 100 }
func plain(_ x: UInt8) -> UInt8 { x + 100 }
@inline(__always) func inl(_ x: UInt8) -> UInt8 { x + 100 }
let big: UInt8 = 200
enum E: Error { case a }
let gover: UInt8 = 200 + 100  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
var gover2: Int = 1 / 0  // no: division by zero
func q1(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q2(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; use(p); a += 100; use(a) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q3(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; do { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q4(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { a += 100 }; use(a) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q5(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; use(c ? a : 1); use(a + 100) }
func q6(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let b = c && plain(1) > 2; use(a + 100); use(b) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q7(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; while c { use(a + 100) } }  // open, no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q8(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; switch c { case true: use(a + 100); default: break } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q9(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; guard c else { return }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q10(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { return }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q11(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(1) } else { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q12(_ p: UInt8, _ c: Bool) { var a: UInt8 = 1; a = 200; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q13(_ p: UInt8, _ c: Bool) { var a: UInt8 = 1; if c { a = 200; use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q14(_ p: UInt8, _ c: Bool) { var a: UInt8 = 1; use(a); a = 200; if c { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q15(_ p: UInt8, _ c: Bool) { var a: UInt8; a = 200; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q16(_ p: UInt8, _ c: Bool) { var a: UInt8; a = 200; if c { use(a + 100) }; a = 1 }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q17(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; use(a + 100); a = 1 }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q18(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a + 100) }; a = 1 }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q19(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a + 100); a = 1 } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q20(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let b = a; if c { use(b + 100) }; a = 1 }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q21(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; for _ in 0..<3 { use(a + 100) }; a = 1 }  // open, no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q22(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; for _ in 0..<3 { a = 200; use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q23(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(p) } else { use(p) }; use(a + 100); a = 1 }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q24(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(p) }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q25(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a) }; use(a + 100) }
func q26(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { use(a) }; use(a + 100); a = 1 }
func q27(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { a = 7 }; if c { a = 200; use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q28(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { a = 2 }; use(1); use(a + 100); g() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q29(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { a = 2 }; g(); use(a + 100) }
func q30(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { a = 2 }; if c { use(a + 100) }; g() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q31(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; func m() { use(a) }; use(a + 100); m() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q32(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; defer { use(a) }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q33(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; defer { a = 1 }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q34(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; [1].forEach { _ in use(a) }; use(a + 100) }
func q35(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; [1].forEach { _ in a = 1 }; use(a + 100) }
func q36(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; [1].forEach { _ in use(a + 100) } }
func q37(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; [1].forEach { _ in use(a + 100) } }
func q38(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; func m() { use(a + 100) }; m() }
func q39(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; do { let b = { a + 100 }; use(b()) } }
func q40(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; defer { use(a + 100) }; use(1) }
func q41(_ p: UInt8, _ c: Bool) { let a: UInt8 = if c { 200 } else { 200 }; use(a + 100) }
func q42(_ p: UInt8, _ c: Bool) { let a: UInt8 = if true { 200 } else { 200 }; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q43(_ p: UInt8, _ c: Bool) { let a: UInt8 = true ? 200 : 1; use(a + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q44(_ p: UInt8, _ c: Bool) { let a: UInt8 = c ? 200 : 100; use(a + a) }
func q45(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; repeat { use(a + 100) } while c }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q46(_ p: UInt8, _ c: Bool) { repeat { let a: UInt8 = 200; use(a + 100) } while c }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q47(_ p: UInt8, _ c: Bool) { for i in [1] { let a: UInt8 = 200; use(a + 100); use(i) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q48(_ p: UInt8, _ c: Bool) { let a: UInt8? = 200; if let a { use(a + 100) } }
func q49(_ p: UInt8, _ c: Bool) { let a: UInt8? = 200; if let b = a, b + 100 > 1 { use(b) } }
func q50(_ p: UInt8, _ c: Bool) { let a: UInt8? = 200; switch a { case let b?: use(b + 100); case nil: break } }
func q51(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; switch a { case let b: use(b + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q52(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; switch a { case let b where b + 100 > 5: use(b); default: break } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q53(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; if a + 100 > 1 { use(1) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q54(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; if c, a + 100 > 1 { use(1) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q55(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; while a + 100 > 1 { use(1) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q56(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; guard a + 100 > 1 else { return }; use(1) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q57(_ p: UInt8, _ c: Bool) { _ = 9223372036854775807 + 1 }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q58(_ p: UInt8, _ c: Bool) { let x = 9223372036854775807 + 1; _ = x }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q59(_ p: UInt8, _ c: Bool) { _ = 1 / 0 }  // no: division by zero
func q60(_ p: UInt8, _ c: Bool) { use(p * 0 + 1) }
func q61(_ p: UInt8, _ c: Bool) { use(1 / (p & 0)) }
func q62(_ p: UInt8, _ c: Bool) { use(1 / (p * 0)) }
func q63(_ p: UInt8, _ c: Bool) { use(1 / (p - p)) }
func q64(_ p: UInt8, _ c: Bool) { use((7 as Int).dividedReportingOverflow(by: 0)) }  // no: division by zero
func q65(_ p: UInt8, _ c: Bool) { use((7 as Int).remainderReportingOverflow(dividingBy: 0)) }  // no: division by zero
func q66(_ p: UInt8, _ c: Bool) { use((7 as Int).addingReportingOverflow(9223372036854775807).partialValue + 1) }
func q67(_ p: UInt8, _ c: Bool) { use(Int(1e18 * 100)) }  // open, no: invalid conversion: '1.0E+20' overflows 'Int'
func q68(_ p: UInt8, _ c: Bool) { use(Int(1e18 + 9e18)) }  // no: invalid conversion: '1.0E+19' overflows 'Int'
func q69(_ p: UInt8, _ c: Bool) { use(Int(2.0) + 9223372036854775807) }  // no: arithmetic operation '2 + 9223372036854775807' (on type 'Int') results in an overflow
func q70(_ p: UInt8, _ c: Bool) { use(Int(-1.0) - 9223372036854775807 - 1) }  // no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q71(_ p: UInt8, _ c: Bool) { use(Int(2.5 * 2) + 9223372036854775807) }  // open, no: arithmetic operation '5 + 9223372036854775807' (on type 'Int') results in an overflow
func q72(_ p: UInt8, _ c: Bool) { use(UInt8(1.0 / 3.0 + 300)) }  // open, no: invalid conversion: '300.33333333333331' overflows 'UInt8'
func q73(_ p: UInt8, _ c: Bool) { use(Int(bitPattern: 18446744073709551615) - 9223372036854775807 - 1) }  // no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q74(_ p: UInt8, _ c: Bool) { use(UInt(bitPattern: -1) + 1) }  // no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt') results in an overflow
func q75(_ p: UInt8, _ c: Bool) { use(Int64(truncatingIfNeeded: 1 as UInt8) + 9223372036854775807) }
func q76(_ p: UInt8, _ c: Bool) { use(Bool(false) ? 1 / 0 : 2) }
func q77(_ p: UInt8, _ c: Bool) { use((c ? 1 : 2) / 0) }  // no: division by zero
func q78(_ p: UInt8, _ c: Bool) { use(Double(1) / 0) }
func q79(_ p: UInt8, _ c: Bool) { func f(_ x: UInt8 = 200 + 100) { use(x) }; f() }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q80(_ p: UInt8, _ c: Bool) { func f(_ x: UInt8 = 200 + 100) { use(x) }; f(1) }  // open, no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q81(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 = 200 + 100 }; use(S()) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q82(_ p: UInt8, _ c: Bool) { struct S { static let a: UInt8 = 200 + 100 }; use(S.a) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q83(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 { let b: UInt8 = 200; return b + 100 } }; use(S().a) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q84(_ p: UInt8, _ c: Bool) { struct S { var a: Int = 1 { didSet { use(9223372036854775807 + 1) } } }; var s = S(); s.a = 2 }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q85(_ p: UInt8, _ c: Bool) { struct S { subscript(i: UInt8) -> UInt8 { 200 + 100 } }; use(S()[1]) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q86(_ p: UInt8, _ c: Bool) { struct S<T> { func f() -> UInt8 { 200 + 100 } }; use(S<Int>().f()) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q87(_ p: UInt8, _ c: Bool) { class K { deinit { use(9223372036854775807 + 1) } }; use(K()) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q88(_ p: UInt8, _ c: Bool) { let a: [Int] = [9223372036854775807 + 1]; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q89(_ p: UInt8, _ c: Bool) { let a = [9223372036854775807 + 1: 1]; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q90(_ p: UInt8, _ c: Bool) { let a: (Int, Int) = (1, 9223372036854775807 + 1); use(a.0) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q91(_ p: UInt8, _ c: Bool) { let a = \[Int].[9223372036854775807 + 1]; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q92(_ p: UInt8, _ c: Bool) { use([1, 2][9223372036854775807 + 1]) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q93(_ p: UInt8, _ c: Bool) { var a = [1]; a[9223372036854775807 + 1] = 2; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q94(_ p: UInt8, _ c: Bool) { let s = "\(1 / 0)"; use(s) }  // no: division by zero
func q95(_ p: UInt8, _ c: Bool) { let a: Any = 9223372036854775807 + 1; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q96(_ p: UInt8, _ c: Bool) { let a: Int? = 9223372036854775807 + 1; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q97(_ p: UInt8, _ c: Bool) { let a = (9223372036854775807 + 1) as Any; use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q98(_ p: UInt8, _ c: Bool) { let a = try? Int(9223372036854775807 + 1); use(a) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q99(_ p: UInt8, _ c: Bool) { func f() throws -> Int { 9223372036854775807 + 1 }; use(try? f()) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q100(_ p: UInt8, _ c: Bool) { func f() async -> Int { 9223372036854775807 + 1 }; use(f) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q101(_ p: UInt8, _ c: Bool) { let g = { 9223372036854775807 + 1 }; use(g()) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q102(_ p: UInt8, _ c: Bool) { let g = { (x: Int) -> Int in x / 0 }; use(g(1)) }  // no: division by zero
func q103(_ p: UInt8, _ c: Bool) { let t = Int.self; use(t.max + 1) }  // open, no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q104(_ p: UInt8, _ c: Bool) { typealias T = UInt8; use(T.max + 1) }  // open, no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q105(_ p: UInt8, _ c: Bool) { func f<T: FixedWidthInteger>(_ x: T) { use(x / 0) }; f(1) }
func q106(_ p: UInt8, _ c: Bool) { func f<T: FixedWidthInteger>(_ x: T) { use(T.max + 1) }; f(1) }
func q107(_ p: UInt8, _ c: Bool) { func f<T: BinaryFloatingPoint>(_ x: T) { use(x / 0) }; f(1.0) }
func q108(_ p: UInt8, _ c: Bool) { let i: Int = 3; use(i / 2 / (i - 3)) }  // no: division by zero
func q109(_ p: UInt8, _ c: Bool) { let i: Int = 3; if i == 3 { use(9223372036854775807 + i) } }  // no: arithmetic operation '9223372036854775807 + 3' (on type 'Int') results in an overflow
func q110(_ p: UInt8, _ c: Bool) { let (q, r) = (7 / 2, 7 % 0); use(q + r) }  // no: division by zero
func q111(_ p: UInt8, _ c: Bool) { let a: Int128 = 170141183460469231731687303715884105727; use(a + 1) }
func q112(_ p: UInt8, _ c: Bool) { let a: UInt128 = 0; use(a - 1) }
func q113(_ p: UInt8, _ c: Bool) { let a: Int128 = 1; use(a / 0) }  // no: division by zero
func q114(_ p: UInt8, _ c: Bool) { let a: UInt64 = 1; use(UInt(a) + UInt.max) }
func q115(_ p: UInt8, _ c: Bool) { let a: Int = 1; use(a.magnitude + UInt.max) }
func q116(_ p: UInt8, _ c: Bool) { use(1 as Int == 1 ? 9223372036854775807 + 1 : 2) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q117(_ p: UInt8, _ c: Bool) { var o: Int? = 1; o = 9223372036854775807 + 1; use(o) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q118(_ p: UInt8, _ c: Bool) { var o: Int? = 1; o? += 9223372036854775807; use(o) }
func q119(_ p: UInt8, _ c: Bool) { let a: Int = 1; use(-a - 9223372036854775807 - 1) }  // open, no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q120(_ p: UInt8, _ c: Bool) { let a: Int = .max; use(a + 1) }  // open, no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q121(_ p: UInt8, _ c: Bool) { let a: Int = .max; let b = a; use(b + b) }  // open, no: arithmetic operation '9223372036854775807 + 9223372036854775807' (on type 'Int') results in an overflow
func q122(_ p: UInt8, _ c: Bool) { let a = Int.max - 1; use(a + 1 + 1) }  // open, no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q123(_ p: UInt8, _ c: Bool) { let a = -Int.max - 1; use(a - 1) }  // open, no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q124(_ p: UInt8, _ c: Bool) { use(Int.max &+ 1 - 1) }  // open, no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q125(_ p: UInt8, _ c: Bool) { use((Int.max &+ 1) - 1) }  // open, no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q126(_ p: UInt8, _ c: Bool) { use(UInt8.max * UInt8.max) }  // open, no: arithmetic operation '255 * 255' (on type 'UInt8') results in an overflow
func q127(_ p: UInt8, _ c: Bool) { use(Int8.max - Int8.min) }  // open, no: arithmetic operation '127 - -128' (on type 'Int8') results in an overflow
func q128(_ p: UInt8, _ c: Bool) { use(Int16.min - Int16.max) }  // open, no: arithmetic operation '-32768 - 32767' (on type 'Int16') results in an overflow
func q129(_ p: UInt8, _ c: Bool) { use(Int32.max * Int32.max) }  // open, no: arithmetic operation '2147483647 * 2147483647' (on type 'Int32') results in an overflow
func q130(_ p: UInt8, _ c: Bool) { while true { use(1 / 0) } }  // no: division by zero
func q131(_ p: UInt8, _ c: Bool) { switch p { case 1: use(1 / 0); default: use(2) } }  // no: division by zero
func q132(_ p: UInt8, _ c: Bool) { switch p { case 1 + 255: use(1); default: use(2) } }  // no: arithmetic operation '1 + 255' (on unsigned 8-bit integer type) results in an overflow
func q133(_ p: UInt8, _ c: Bool) { switch p { case 1: fallthrough; default: use(1 / 0) } }  // no: division by zero
func q134(_ p: UInt8, _ c: Bool) { do { use(1 / 0) } catch { } }  // no: division by zero
func q135(_ p: UInt8, _ c: Bool) { if #available(macOS 99, *) { use(1 / 0) } }  // no: division by zero
func q136(_ p: UInt8, _ c: Bool) { return; func m() { use(1 / 0) } }  // no: division by zero
func q137(_ p: UInt8, _ c: Bool) { let u: () = (); use(u); return; use(1 / 0) }
func q138(_ p: UInt8, _ c: Bool) { if c { return } else { return }; use(1 / 0) }
func q139(_ p: UInt8, _ c: Bool) { if c { fatalError() } else { return }; use(1 / 0) }
func q140(_ p: UInt8, _ c: Bool) { while c { break; use(1 / 0) } }
func q141(_ p: UInt8, _ c: Bool) { while c { continue; use(1 / 0) } }
func q142(_ p: UInt8, _ c: Bool) { while true { if c { break } }; use(1 / 0) }  // no: division by zero
func q143(_ p: UInt8, _ c: Bool) { repeat { } while true; use(1 / 0) }
func q144(_ p: UInt8, _ c: Bool) { repeat { use(1 / 0) } while false }  // no: division by zero
func q145(_ p: UInt8, _ c: Bool) { repeat { break } while true; use(1 / 0) }  // no: division by zero
func q146(_ p: UInt8, _ c: Bool) { do { return }; use(1 / 0) }
func q147(_ p: UInt8, _ c: Bool) { do { throw E.a } catch { return }; use(1 / 0) }
func q148(_ p: UInt8, _ c: Bool) { guard c else { fatalError(); use(1 / 0) } }
func q149(_ p: UInt8, _ c: Bool) { if true { use(1) } else { use(1 / 0) } }
func q150(_ p: UInt8, _ c: Bool) { if (false) { use(1 / 0) } }
func q151(_ p: UInt8, _ c: Bool) { if false || false { use(1 / 0) } }  // no: division by zero
func q152(_ p: UInt8, _ c: Bool) { if false, c { use(1 / 0) } }
func q153(_ p: UInt8, _ c: Bool) { if c, false { use(1 / 0) } }
func q154(_ p: UInt8, _ c: Bool) { if c, true { use(1) } else { use(1 / 0) } }  // no: division by zero
func q155(_ p: UInt8, _ c: Bool) { while true { use(1) }; use(1 / 0) }
func q156(_ p: UInt8, _ c: Bool) { while c, false { use(1 / 0) } }
