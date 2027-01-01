@inline(never) func use<T>(_ x: T) { }
@inline(never) func arg() -> UInt8 { 1 }
func q1(_ p: UInt8, _ c: Bool) { let x: Int = -9223372036854775808; use(x) }
func q2(_ p: UInt8, _ c: Bool) { let x: Int = -9223372036854775809; use(x) }  // no: integer literal '-9223372036854775809' overflows when stored into 'Int'
func q3(_ p: UInt8, _ c: Bool) { let x: Int = 9223372036854775807; use(x) }
func q4(_ p: UInt8, _ c: Bool) { let x: Int = 9223372036854775808; use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q5(_ p: UInt8, _ c: Bool) { let x = Int(9223372036854775808); use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q6(_ p: UInt8, _ c: Bool) { let x = 9223372036854775808 as Int; use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q7(_ p: UInt8, _ c: Bool) { let x: Int = -(9223372036854775808); use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q8(_ p: UInt8, _ c: Bool) { let b: Int = 9223372036854775807; let x = b + 1; use(x) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q9(_ p: UInt8, _ c: Bool) { let b: Int = -9223372036854775808; let x = b - 1; use(x) }  // no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q10(_ p: UInt8, _ c: Bool) { let x: Int = 9223372036854775807 + 1; use(x) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q11(_ p: UInt8, _ c: Bool) { let b: Int = 9223372036854775807; use(b * 2) }  // no: arithmetic operation '9223372036854775807 * 2' (on type 'Int') results in an overflow
func q12(_ p: UInt8, _ c: Bool) { let b: Int = 1; use(b / 0) }  // no: division by zero
func q13(_ p: UInt8, _ c: Bool) { let b: Int = 1; use(b % 0) }  // no: division by zero
func q14(_ p: UInt8, _ c: Bool) { let b: Int = 1; use(b << 64) }
func q15(_ p: UInt8, _ c: Bool) { let b: Int = 1; use(b &<< 64) }
func q16(_ p: UInt8, _ c: Bool) { let b: Int = 1; use(b >> 64) }
func q17(_ p: UInt8, _ c: Bool) { let b: Int = -9223372036854775808; use(b / -1) }  // no: division '-9223372036854775808 / -1' results in an overflow
func q18(_ p: UInt8, _ c: Bool) { func f(_ v: Int) { if v == 9223372036854775808 { use(v) } }; f(1) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q19(_ p: UInt8, _ c: Bool) { func f(_ v: Int) { switch v { case 9223372036854775808: use(v); default: break } }; f(1) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q20(_ p: UInt8, _ c: Bool) { let x: Int128 = -170141183460469231731687303715884105728; use(x) }
func q21(_ p: UInt8, _ c: Bool) { let x: Int128 = -170141183460469231731687303715884105729; use(x) }  // no: integer literal '-170141183460469231731687303715884105729' overflows when stored into 'Int128'
func q22(_ p: UInt8, _ c: Bool) { let x: Int128 = 170141183460469231731687303715884105727; use(x) }
func q23(_ p: UInt8, _ c: Bool) { let x: Int128 = 170141183460469231731687303715884105728; use(x) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q24(_ p: UInt8, _ c: Bool) { let x = Int128(170141183460469231731687303715884105728); use(x) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q25(_ p: UInt8, _ c: Bool) { let x = 170141183460469231731687303715884105728 as Int128; use(x) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q26(_ p: UInt8, _ c: Bool) { let x: Int128 = -(170141183460469231731687303715884105728); use(x) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q27(_ p: UInt8, _ c: Bool) { let b: Int128 = 170141183460469231731687303715884105727; let x = b + 1; use(x) }
func q28(_ p: UInt8, _ c: Bool) { let b: Int128 = -170141183460469231731687303715884105728; let x = b - 1; use(x) }
func q29(_ p: UInt8, _ c: Bool) { let x: Int128 = 170141183460469231731687303715884105727 + 1; use(x) }
func q30(_ p: UInt8, _ c: Bool) { let b: Int128 = 170141183460469231731687303715884105727; use(b * 2) }
func q31(_ p: UInt8, _ c: Bool) { let b: Int128 = 1; use(b / 0) }  // no: division by zero
func q32(_ p: UInt8, _ c: Bool) { let b: Int128 = 1; use(b % 0) }  // no: division by zero
func q33(_ p: UInt8, _ c: Bool) { let b: Int128 = 1; use(b << 128) }
func q34(_ p: UInt8, _ c: Bool) { let b: Int128 = 1; use(b &<< 128) }
func q35(_ p: UInt8, _ c: Bool) { let b: Int128 = 1; use(b >> 128) }
func q36(_ p: UInt8, _ c: Bool) { let b: Int128 = -170141183460469231731687303715884105728; use(b / -1) }  // no: division '-170141183460469231731687303715884105728 / -1' results in an overflow
func q37(_ p: UInt8, _ c: Bool) { func f(_ v: Int128) { if v == 170141183460469231731687303715884105728 { use(v) } }; f(1) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q38(_ p: UInt8, _ c: Bool) { func f(_ v: Int128) { switch v { case 170141183460469231731687303715884105728: use(v); default: break } }; f(1) }  // no: integer literal '170141183460469231731687303715884105728' overflows when stored into 'Int128'
func q39(_ p: UInt8, _ c: Bool) { let x: Int16 = -32768; use(x) }
func q40(_ p: UInt8, _ c: Bool) { let x: Int16 = -32769; use(x) }  // no: integer literal '-32769' overflows when stored into 'Int16'
func q41(_ p: UInt8, _ c: Bool) { let x: Int16 = 32767; use(x) }
func q42(_ p: UInt8, _ c: Bool) { let x: Int16 = 32768; use(x) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q43(_ p: UInt8, _ c: Bool) { let x = Int16(32768); use(x) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q44(_ p: UInt8, _ c: Bool) { let x = 32768 as Int16; use(x) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q45(_ p: UInt8, _ c: Bool) { let x: Int16 = -(32768); use(x) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q46(_ p: UInt8, _ c: Bool) { let b: Int16 = 32767; let x = b + 1; use(x) }  // no: arithmetic operation '32767 + 1' (on type 'Int16') results in an overflow
func q47(_ p: UInt8, _ c: Bool) { let b: Int16 = -32768; let x = b - 1; use(x) }  // no: arithmetic operation '-32768 - 1' (on type 'Int16') results in an overflow
func q48(_ p: UInt8, _ c: Bool) { let x: Int16 = 32767 + 1; use(x) }  // no: arithmetic operation '32767 + 1' (on type 'Int16') results in an overflow
func q49(_ p: UInt8, _ c: Bool) { let b: Int16 = 32767; use(b * 2) }  // no: arithmetic operation '32767 * 2' (on type 'Int16') results in an overflow
func q50(_ p: UInt8, _ c: Bool) { let b: Int16 = 1; use(b / 0) }  // no: division by zero
func q51(_ p: UInt8, _ c: Bool) { let b: Int16 = 1; use(b % 0) }  // no: division by zero
func q52(_ p: UInt8, _ c: Bool) { let b: Int16 = 1; use(b << 16) }
func q53(_ p: UInt8, _ c: Bool) { let b: Int16 = 1; use(b &<< 16) }
func q54(_ p: UInt8, _ c: Bool) { let b: Int16 = 1; use(b >> 16) }
func q55(_ p: UInt8, _ c: Bool) { let b: Int16 = -32768; use(b / -1) }  // no: division '-32768 / -1' results in an overflow
func q56(_ p: UInt8, _ c: Bool) { func f(_ v: Int16) { if v == 32768 { use(v) } }; f(1) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q57(_ p: UInt8, _ c: Bool) { func f(_ v: Int16) { switch v { case 32768: use(v); default: break } }; f(1) }  // no: integer literal '32768' overflows when stored into 'Int16'
func q58(_ p: UInt8, _ c: Bool) { let x: Int32 = -2147483648; use(x) }
func q59(_ p: UInt8, _ c: Bool) { let x: Int32 = -2147483649; use(x) }  // no: integer literal '-2147483649' overflows when stored into 'Int32'
func q60(_ p: UInt8, _ c: Bool) { let x: Int32 = 2147483647; use(x) }
func q61(_ p: UInt8, _ c: Bool) { let x: Int32 = 2147483648; use(x) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q62(_ p: UInt8, _ c: Bool) { let x = Int32(2147483648); use(x) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q63(_ p: UInt8, _ c: Bool) { let x = 2147483648 as Int32; use(x) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q64(_ p: UInt8, _ c: Bool) { let x: Int32 = -(2147483648); use(x) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q65(_ p: UInt8, _ c: Bool) { let b: Int32 = 2147483647; let x = b + 1; use(x) }  // no: arithmetic operation '2147483647 + 1' (on type 'Int32') results in an overflow
func q66(_ p: UInt8, _ c: Bool) { let b: Int32 = -2147483648; let x = b - 1; use(x) }  // no: arithmetic operation '-2147483648 - 1' (on type 'Int32') results in an overflow
func q67(_ p: UInt8, _ c: Bool) { let x: Int32 = 2147483647 + 1; use(x) }  // no: arithmetic operation '2147483647 + 1' (on type 'Int32') results in an overflow
func q68(_ p: UInt8, _ c: Bool) { let b: Int32 = 2147483647; use(b * 2) }  // no: arithmetic operation '2147483647 * 2' (on type 'Int32') results in an overflow
func q69(_ p: UInt8, _ c: Bool) { let b: Int32 = 1; use(b / 0) }  // no: division by zero
func q70(_ p: UInt8, _ c: Bool) { let b: Int32 = 1; use(b % 0) }  // no: division by zero
func q71(_ p: UInt8, _ c: Bool) { let b: Int32 = 1; use(b << 32) }
func q72(_ p: UInt8, _ c: Bool) { let b: Int32 = 1; use(b &<< 32) }
func q73(_ p: UInt8, _ c: Bool) { let b: Int32 = 1; use(b >> 32) }
func q74(_ p: UInt8, _ c: Bool) { let b: Int32 = -2147483648; use(b / -1) }  // no: division '-2147483648 / -1' results in an overflow
func q75(_ p: UInt8, _ c: Bool) { func f(_ v: Int32) { if v == 2147483648 { use(v) } }; f(1) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q76(_ p: UInt8, _ c: Bool) { func f(_ v: Int32) { switch v { case 2147483648: use(v); default: break } }; f(1) }  // no: integer literal '2147483648' overflows when stored into 'Int32'
func q77(_ p: UInt8, _ c: Bool) { let x: Int64 = -9223372036854775808; use(x) }
func q78(_ p: UInt8, _ c: Bool) { let x: Int64 = -9223372036854775809; use(x) }  // no: integer literal '-9223372036854775809' overflows when stored into 'Int64'
func q79(_ p: UInt8, _ c: Bool) { let x: Int64 = 9223372036854775807; use(x) }
func q80(_ p: UInt8, _ c: Bool) { let x: Int64 = 9223372036854775808; use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q81(_ p: UInt8, _ c: Bool) { let x = Int64(9223372036854775808); use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q82(_ p: UInt8, _ c: Bool) { let x = 9223372036854775808 as Int64; use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q83(_ p: UInt8, _ c: Bool) { let x: Int64 = -(9223372036854775808); use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q84(_ p: UInt8, _ c: Bool) { let b: Int64 = 9223372036854775807; let x = b + 1; use(x) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int64') results in an overflow
func q85(_ p: UInt8, _ c: Bool) { let b: Int64 = -9223372036854775808; let x = b - 1; use(x) }  // no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int64') results in an overflow
func q86(_ p: UInt8, _ c: Bool) { let x: Int64 = 9223372036854775807 + 1; use(x) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int64') results in an overflow
func q87(_ p: UInt8, _ c: Bool) { let b: Int64 = 9223372036854775807; use(b * 2) }  // no: arithmetic operation '9223372036854775807 * 2' (on type 'Int64') results in an overflow
func q88(_ p: UInt8, _ c: Bool) { let b: Int64 = 1; use(b / 0) }  // no: division by zero
func q89(_ p: UInt8, _ c: Bool) { let b: Int64 = 1; use(b % 0) }  // no: division by zero
func q90(_ p: UInt8, _ c: Bool) { let b: Int64 = 1; use(b << 64) }
func q91(_ p: UInt8, _ c: Bool) { let b: Int64 = 1; use(b &<< 64) }
func q92(_ p: UInt8, _ c: Bool) { let b: Int64 = 1; use(b >> 64) }
func q93(_ p: UInt8, _ c: Bool) { let b: Int64 = -9223372036854775808; use(b / -1) }  // no: division '-9223372036854775808 / -1' results in an overflow
func q94(_ p: UInt8, _ c: Bool) { func f(_ v: Int64) { if v == 9223372036854775808 { use(v) } }; f(1) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q95(_ p: UInt8, _ c: Bool) { func f(_ v: Int64) { switch v { case 9223372036854775808: use(v); default: break } }; f(1) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int64'
func q96(_ p: UInt8, _ c: Bool) { let x: Int8 = -128; use(x) }
func q97(_ p: UInt8, _ c: Bool) { let x: Int8 = -129; use(x) }  // no: integer literal '-129' overflows when stored into 'Int8'
func q98(_ p: UInt8, _ c: Bool) { let x: Int8 = 127; use(x) }
func q99(_ p: UInt8, _ c: Bool) { let x: Int8 = 128; use(x) }  // no: integer literal '128' overflows when stored into 'Int8'
func q100(_ p: UInt8, _ c: Bool) { let x = Int8(128); use(x) }  // no: integer literal '128' overflows when stored into 'Int8'
func q101(_ p: UInt8, _ c: Bool) { let x = 128 as Int8; use(x) }  // no: integer literal '128' overflows when stored into 'Int8'
func q102(_ p: UInt8, _ c: Bool) { let x: Int8 = -(128); use(x) }  // no: integer literal '128' overflows when stored into 'Int8'
func q103(_ p: UInt8, _ c: Bool) { let b: Int8 = 127; let x = b + 1; use(x) }  // no: arithmetic operation '127 + 1' (on type 'Int8') results in an overflow
func q104(_ p: UInt8, _ c: Bool) { let b: Int8 = -128; let x = b - 1; use(x) }  // no: arithmetic operation '-128 - 1' (on type 'Int8') results in an overflow
func q105(_ p: UInt8, _ c: Bool) { let x: Int8 = 127 + 1; use(x) }  // no: arithmetic operation '127 + 1' (on type 'Int8') results in an overflow
func q106(_ p: UInt8, _ c: Bool) { let b: Int8 = 127; use(b * 2) }  // no: arithmetic operation '127 * 2' (on type 'Int8') results in an overflow
func q107(_ p: UInt8, _ c: Bool) { let b: Int8 = 1; use(b / 0) }  // no: division by zero
func q108(_ p: UInt8, _ c: Bool) { let b: Int8 = 1; use(b % 0) }  // no: division by zero
func q109(_ p: UInt8, _ c: Bool) { let b: Int8 = 1; use(b << 8) }
func q110(_ p: UInt8, _ c: Bool) { let b: Int8 = 1; use(b &<< 8) }
func q111(_ p: UInt8, _ c: Bool) { let b: Int8 = 1; use(b >> 8) }
func q112(_ p: UInt8, _ c: Bool) { let b: Int8 = -128; use(b / -1) }  // no: division '-128 / -1' results in an overflow
func q113(_ p: UInt8, _ c: Bool) { func f(_ v: Int8) { if v == 128 { use(v) } }; f(1) }  // no: integer literal '128' overflows when stored into 'Int8'
func q114(_ p: UInt8, _ c: Bool) { func f(_ v: Int8) { switch v { case 128: use(v); default: break } }; f(1) }  // no: integer literal '128' overflows when stored into 'Int8'
func q115(_ p: UInt8, _ c: Bool) { let x: UInt = 0; use(x) }
func q116(_ p: UInt8, _ c: Bool) { let x: UInt = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt'
func q117(_ p: UInt8, _ c: Bool) { let x: UInt = 18446744073709551615; use(x) }
func q118(_ p: UInt8, _ c: Bool) { let x: UInt = 18446744073709551616; use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt'
func q119(_ p: UInt8, _ c: Bool) { let x = UInt(18446744073709551616); use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt'
func q120(_ p: UInt8, _ c: Bool) { let x = 18446744073709551616 as UInt; use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt'
func q122(_ p: UInt8, _ c: Bool) { let b: UInt = 18446744073709551615; let x = b + 1; use(x) }  // no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt') results in an overflow
func q123(_ p: UInt8, _ c: Bool) { let b: UInt = 0; let x = b - 1; use(x) }  // no: arithmetic operation '0 - 1' (on type 'UInt') results in an overflow
func q124(_ p: UInt8, _ c: Bool) { let x: UInt = 18446744073709551615 + 1; use(x) }  // no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt') results in an overflow
func q125(_ p: UInt8, _ c: Bool) { let b: UInt = 18446744073709551615; use(b * 2) }  // no: arithmetic operation '18446744073709551615 * 2' (on type 'UInt') results in an overflow
func q126(_ p: UInt8, _ c: Bool) { let b: UInt = 1; use(b / 0) }  // no: division by zero
func q127(_ p: UInt8, _ c: Bool) { let b: UInt = 1; use(b % 0) }  // no: division by zero
func q128(_ p: UInt8, _ c: Bool) { let b: UInt = 1; use(b << 64) }
func q129(_ p: UInt8, _ c: Bool) { func f(_ v: UInt) { if v == 18446744073709551616 { use(v) } }; f(1) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt'
func q130(_ p: UInt8, _ c: Bool) { func f(_ v: UInt) { switch v { case 18446744073709551616: use(v); default: break } }; f(1) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt'
func q131(_ p: UInt8, _ c: Bool) { let x: UInt128 = 0; use(x) }
func q132(_ p: UInt8, _ c: Bool) { let x: UInt128 = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt128'
func q133(_ p: UInt8, _ c: Bool) { let x: UInt128 = 340282366920938463463374607431768211455; use(x) }
func q134(_ p: UInt8, _ c: Bool) { let x: UInt128 = 340282366920938463463374607431768211456; use(x) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'UInt128'
func q135(_ p: UInt8, _ c: Bool) { let x = UInt128(340282366920938463463374607431768211456); use(x) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'UInt128'
func q136(_ p: UInt8, _ c: Bool) { let x = 340282366920938463463374607431768211456 as UInt128; use(x) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'UInt128'
func q138(_ p: UInt8, _ c: Bool) { let b: UInt128 = 340282366920938463463374607431768211455; let x = b + 1; use(x) }
func q139(_ p: UInt8, _ c: Bool) { let b: UInt128 = 0; let x = b - 1; use(x) }
func q140(_ p: UInt8, _ c: Bool) { let x: UInt128 = 340282366920938463463374607431768211455 + 1; use(x) }
func q141(_ p: UInt8, _ c: Bool) { let b: UInt128 = 340282366920938463463374607431768211455; use(b * 2) }
func q142(_ p: UInt8, _ c: Bool) { let b: UInt128 = 1; use(b / 0) }  // no: division by zero
func q143(_ p: UInt8, _ c: Bool) { let b: UInt128 = 1; use(b % 0) }  // no: division by zero
func q144(_ p: UInt8, _ c: Bool) { let b: UInt128 = 1; use(b << 128) }
func q145(_ p: UInt8, _ c: Bool) { func f(_ v: UInt128) { if v == 340282366920938463463374607431768211456 { use(v) } }; f(1) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'UInt128'
func q146(_ p: UInt8, _ c: Bool) { func f(_ v: UInt128) { switch v { case 340282366920938463463374607431768211456: use(v); default: break } }; f(1) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'UInt128'
func q147(_ p: UInt8, _ c: Bool) { let x: UInt16 = 0; use(x) }
func q148(_ p: UInt8, _ c: Bool) { let x: UInt16 = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt16'
func q149(_ p: UInt8, _ c: Bool) { let x: UInt16 = 65535; use(x) }
func q150(_ p: UInt8, _ c: Bool) { let x: UInt16 = 65536; use(x) }  // no: integer literal '65536' overflows when stored into 'UInt16'
func q151(_ p: UInt8, _ c: Bool) { let x = UInt16(65536); use(x) }  // no: integer literal '65536' overflows when stored into 'UInt16'
func q152(_ p: UInt8, _ c: Bool) { let x = 65536 as UInt16; use(x) }  // no: integer literal '65536' overflows when stored into 'UInt16'
func q154(_ p: UInt8, _ c: Bool) { let b: UInt16 = 65535; let x = b + 1; use(x) }  // no: arithmetic operation '65535 + 1' (on type 'UInt16') results in an overflow
func q155(_ p: UInt8, _ c: Bool) { let b: UInt16 = 0; let x = b - 1; use(x) }  // no: arithmetic operation '0 - 1' (on type 'UInt16') results in an overflow
func q156(_ p: UInt8, _ c: Bool) { let x: UInt16 = 65535 + 1; use(x) }  // no: arithmetic operation '65535 + 1' (on type 'UInt16') results in an overflow
func q157(_ p: UInt8, _ c: Bool) { let b: UInt16 = 65535; use(b * 2) }  // no: arithmetic operation '65535 * 2' (on type 'UInt16') results in an overflow
func q158(_ p: UInt8, _ c: Bool) { let b: UInt16 = 1; use(b / 0) }  // no: division by zero
func q159(_ p: UInt8, _ c: Bool) { let b: UInt16 = 1; use(b % 0) }  // no: division by zero
func q160(_ p: UInt8, _ c: Bool) { let b: UInt16 = 1; use(b << 16) }
func q161(_ p: UInt8, _ c: Bool) { func f(_ v: UInt16) { if v == 65536 { use(v) } }; f(1) }  // no: integer literal '65536' overflows when stored into 'UInt16'
func q162(_ p: UInt8, _ c: Bool) { func f(_ v: UInt16) { switch v { case 65536: use(v); default: break } }; f(1) }  // no: integer literal '65536' overflows when stored into 'UInt16'
func q163(_ p: UInt8, _ c: Bool) { let x: UInt32 = 0; use(x) }
func q164(_ p: UInt8, _ c: Bool) { let x: UInt32 = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt32'
func q165(_ p: UInt8, _ c: Bool) { let x: UInt32 = 4294967295; use(x) }
func q166(_ p: UInt8, _ c: Bool) { let x: UInt32 = 4294967296; use(x) }  // no: integer literal '4294967296' overflows when stored into 'UInt32'
func q167(_ p: UInt8, _ c: Bool) { let x = UInt32(4294967296); use(x) }  // no: integer literal '4294967296' overflows when stored into 'UInt32'
func q168(_ p: UInt8, _ c: Bool) { let x = 4294967296 as UInt32; use(x) }  // no: integer literal '4294967296' overflows when stored into 'UInt32'
func q170(_ p: UInt8, _ c: Bool) { let b: UInt32 = 4294967295; let x = b + 1; use(x) }  // no: arithmetic operation '4294967295 + 1' (on type 'UInt32') results in an overflow
func q171(_ p: UInt8, _ c: Bool) { let b: UInt32 = 0; let x = b - 1; use(x) }  // no: arithmetic operation '0 - 1' (on type 'UInt32') results in an overflow
func q172(_ p: UInt8, _ c: Bool) { let x: UInt32 = 4294967295 + 1; use(x) }  // no: arithmetic operation '4294967295 + 1' (on type 'UInt32') results in an overflow
func q173(_ p: UInt8, _ c: Bool) { let b: UInt32 = 4294967295; use(b * 2) }  // no: arithmetic operation '4294967295 * 2' (on type 'UInt32') results in an overflow
func q174(_ p: UInt8, _ c: Bool) { let b: UInt32 = 1; use(b / 0) }  // no: division by zero
func q175(_ p: UInt8, _ c: Bool) { let b: UInt32 = 1; use(b % 0) }  // no: division by zero
func q176(_ p: UInt8, _ c: Bool) { let b: UInt32 = 1; use(b << 32) }
func q177(_ p: UInt8, _ c: Bool) { func f(_ v: UInt32) { if v == 4294967296 { use(v) } }; f(1) }  // no: integer literal '4294967296' overflows when stored into 'UInt32'
func q178(_ p: UInt8, _ c: Bool) { func f(_ v: UInt32) { switch v { case 4294967296: use(v); default: break } }; f(1) }  // no: integer literal '4294967296' overflows when stored into 'UInt32'
func q179(_ p: UInt8, _ c: Bool) { let x: UInt64 = 0; use(x) }
func q180(_ p: UInt8, _ c: Bool) { let x: UInt64 = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt64'
func q181(_ p: UInt8, _ c: Bool) { let x: UInt64 = 18446744073709551615; use(x) }
func q182(_ p: UInt8, _ c: Bool) { let x: UInt64 = 18446744073709551616; use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q183(_ p: UInt8, _ c: Bool) { let x = UInt64(18446744073709551616); use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q184(_ p: UInt8, _ c: Bool) { let x = 18446744073709551616 as UInt64; use(x) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q186(_ p: UInt8, _ c: Bool) { let b: UInt64 = 18446744073709551615; let x = b + 1; use(x) }  // no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt64') results in an overflow
func q187(_ p: UInt8, _ c: Bool) { let b: UInt64 = 0; let x = b - 1; use(x) }  // no: arithmetic operation '0 - 1' (on type 'UInt64') results in an overflow
func q188(_ p: UInt8, _ c: Bool) { let x: UInt64 = 18446744073709551615 + 1; use(x) }  // no: arithmetic operation '18446744073709551615 + 1' (on type 'UInt64') results in an overflow
func q189(_ p: UInt8, _ c: Bool) { let b: UInt64 = 18446744073709551615; use(b * 2) }  // no: arithmetic operation '18446744073709551615 * 2' (on type 'UInt64') results in an overflow
func q190(_ p: UInt8, _ c: Bool) { let b: UInt64 = 1; use(b / 0) }  // no: division by zero
func q191(_ p: UInt8, _ c: Bool) { let b: UInt64 = 1; use(b % 0) }  // no: division by zero
func q192(_ p: UInt8, _ c: Bool) { let b: UInt64 = 1; use(b << 64) }
func q193(_ p: UInt8, _ c: Bool) { func f(_ v: UInt64) { if v == 18446744073709551616 { use(v) } }; f(1) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q194(_ p: UInt8, _ c: Bool) { func f(_ v: UInt64) { switch v { case 18446744073709551616: use(v); default: break } }; f(1) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q195(_ p: UInt8, _ c: Bool) { let x: UInt8 = 0; use(x) }
func q196(_ p: UInt8, _ c: Bool) { let x: UInt8 = -1; use(x) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt8'
func q197(_ p: UInt8, _ c: Bool) { let x: UInt8 = 255; use(x) }
func q198(_ p: UInt8, _ c: Bool) { let x: UInt8 = 256; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q199(_ p: UInt8, _ c: Bool) { let x = UInt8(256); use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q200(_ p: UInt8, _ c: Bool) { let x = 256 as UInt8; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q202(_ p: UInt8, _ c: Bool) { let b: UInt8 = 255; let x = b + 1; use(x) }  // no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q203(_ p: UInt8, _ c: Bool) { let b: UInt8 = 0; let x = b - 1; use(x) }  // no: arithmetic operation '0 - 1' (on type 'UInt8') results in an overflow
func q204(_ p: UInt8, _ c: Bool) { let x: UInt8 = 255 + 1; use(x) }  // no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q205(_ p: UInt8, _ c: Bool) { let b: UInt8 = 255; use(b * 2) }  // no: arithmetic operation '255 * 2' (on type 'UInt8') results in an overflow
func q206(_ p: UInt8, _ c: Bool) { let b: UInt8 = 1; use(b / 0) }  // no: division by zero
func q207(_ p: UInt8, _ c: Bool) { let b: UInt8 = 1; use(b % 0) }  // no: division by zero
func q208(_ p: UInt8, _ c: Bool) { let b: UInt8 = 1; use(b << 8) }
func q209(_ p: UInt8, _ c: Bool) { func f(_ v: UInt8) { if v == 256 { use(v) } }; f(1) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q210(_ p: UInt8, _ c: Bool) { func f(_ v: UInt8) { switch v { case 256: use(v); default: break } }; f(1) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q211(_ p: UInt8, _ c: Bool) { let b: UInt8 = 2; let x = b + 256; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q212(_ p: UInt8, _ c: Bool) { let b: UInt8 = 2; let x = 256 + b; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q213(_ p: UInt8, _ c: Bool) { let x: UInt8 = p + 256; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q214(_ p: UInt8, _ c: Bool) { let x: UInt8 = p &+ 256; use(x) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q215(_ p: UInt8, _ c: Bool) { let r: ClosedRange<UInt8> = 0...256; use(r) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q216(_ p: UInt8, _ c: Bool) { let r: Range<UInt8> = 0..<256; use(r) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q217(_ p: UInt8, _ c: Bool) { switch p { case 0...256: use(p); default: break } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q218(_ p: UInt8, _ c: Bool) { switch p { case -1: use(p); default: break } }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt8'
func q219(_ p: UInt8, _ c: Bool) { switch p { case 0..<300: use(p); default: break } }  // no: integer literal '300' overflows when stored into 'UInt8'
func q220(_ p: UInt8, _ c: Bool) { if case 256 = p { use(p) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q221(_ p: UInt8, _ c: Bool) { if case (256, 1) = (p, p) { use(p) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q222(_ p: UInt8, _ c: Bool) { let a: [UInt8] = [1, 256, 3]; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q223(_ p: UInt8, _ c: Bool) { let a: [UInt8: Int8] = [256: 128]; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q224(_ p: UInt8, _ c: Bool) { let a: Set<Int8> = [128]; use(a) }  // no: integer literal '128' overflows when stored into 'Set<Int8>.ArrayLiteralElement' (aka 'Int8')
func q225(_ p: UInt8, _ c: Bool) { let a: (UInt8, Int8) = (256, 128); use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q226(_ p: UInt8, _ c: Bool) { let a: UInt8? = 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q227(_ p: UInt8, _ c: Bool) { let a: UInt8?? = 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q228(_ p: UInt8, _ c: Bool) { let a: [UInt8?] = [256]; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q229(_ p: UInt8, _ c: Bool) { let a = c ? 256 : p; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q230(_ p: UInt8, _ c: Bool) { let a = p > 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q231(_ p: UInt8, _ c: Bool) { let a = p == -1; use(a) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt8'
func q232(_ p: UInt8, _ c: Bool) { var a = p; a += 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q233(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; a += 100; use(a) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q234(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { a = 1 }; a += 100; use(a) }
func q235(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; if c { a = 1 }; use(a); a = 255; use(a + 1) }  // no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q236(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; if c { use(a + 100) } }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q237(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; let g = { a + 100 }; use(g()) }
func q238(_ p: UInt8, _ c: Bool) { var a: UInt8 = 200; let g = { a + 100 }; a = 1; use(g()) }
func q239(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200, b: UInt8 = 100; use(a + b) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q240(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200, b: UInt8 = 100; use(b - a) }  // no: arithmetic operation '100 - 200' (on type 'UInt8') results in an overflow
func q241(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200, b: UInt8 = 100; use(a * b) }  // no: arithmetic operation '200 * 100' (on type 'UInt8') results in an overflow
func q242(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use(a + 50 + 50) }  // no: arithmetic operation '250 + 50' (on type 'UInt8') results in an overflow
func q243(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use((a + 50) + 50) }  // no: arithmetic operation '250 + 50' (on type 'UInt8') results in an overflow
func q244(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; use(a - 100 + 200) }  // no: arithmetic operation '100 + 200' (on type 'UInt8') results in an overflow
func q245(_ p: UInt8, _ c: Bool) { let a = 9223372036854775807; use(a + 1) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q246(_ p: UInt8, _ c: Bool) { use(9223372036854775807 + 1) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q247(_ p: UInt8, _ c: Bool) { use(-9223372036854775808 - 1) }  // no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q248(_ p: UInt8, _ c: Bool) { use(9223372036854775808) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q249(_ p: UInt8, _ c: Bool) { use(-9223372036854775809) }  // no: integer literal '-9223372036854775809' overflows when stored into 'Int'
func q250(_ p: UInt8, _ c: Bool) { use(-9223372036854775808) }
func q253(_ p: UInt8, _ c: Bool) { use(1 / 0) }  // no: division by zero
func q254(_ p: UInt8, _ c: Bool) { use(1 % 0) }  // no: division by zero
func q255(_ p: UInt8, _ c: Bool) { use(1 / (1 - 1)) }  // no: division by zero
func q256(_ p: UInt8, _ c: Bool) { let z = 0; use(1 / z) }  // no: division by zero
func q257(_ p: UInt8, _ c: Bool) { let z = 0; use(5 % z) }  // no: division by zero
func q258(_ p: UInt8, _ c: Bool) { var z = 0; use(5 % z); z = 1 }  // no: division by zero
func q259(_ p: UInt8, _ c: Bool) { let y = Int(p); use(y / 0) }  // no: division by zero
func q260(_ p: UInt8, _ c: Bool) { let y = Int(p); use(y % 0) }  // no: division by zero
func q261(_ p: UInt8, _ c: Bool) { var y = Int(p); y /= 0; use(y) }  // no: division by zero
func q262(_ p: UInt8, _ c: Bool) { var y = Int(p); y %= 0; use(y) }  // no: division by zero
func q263(_ p: UInt8, _ c: Bool) { use(p / 0) }  // no: division by zero
func q264(_ p: UInt8, _ c: Bool) { use(1.0 / 0.0) }
func q265(_ p: UInt8, _ c: Bool) { use(1.0 / 0) }
func q266(_ p: UInt8, _ c: Bool) { use(1 << 64) }
func q267(_ p: UInt8, _ c: Bool) { use(1 << -1) }
func q268(_ p: UInt8, _ c: Bool) { use(1 >> 64) }
func q269(_ p: UInt8, _ c: Bool) { use(1 &<< 64) }
func q270(_ p: UInt8, _ c: Bool) { use(p << 8) }
func q271(_ p: UInt8, _ c: Bool) { use(p << 256) }
func q272(_ p: UInt8, _ c: Bool) { use(p >> 8) }
func q273(_ p: UInt8, _ c: Bool) { var y = 1; y <<= 64; use(y) }
func q274(_ p: UInt8, _ c: Bool) { use(UInt8(256)) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q275(_ p: UInt8, _ c: Bool) { use(UInt8(300 as Int)) }
func q276(_ p: UInt8, _ c: Bool) { use(UInt8(-1)) }  // no: negative integer '-1' overflows when stored into unsigned type 'UInt8'
func q277(_ p: UInt8, _ c: Bool) { use(UInt8(-1 as Int)) }
func q278(_ p: UInt8, _ c: Bool) { let i = 300; use(UInt8(i)) }
func q279(_ p: UInt8, _ c: Bool) { let i = -1; use(UInt(i)) }
func q280(_ p: UInt8, _ c: Bool) { let i = 300; use(UInt8(truncatingIfNeeded: i)) }
func q281(_ p: UInt8, _ c: Bool) { use(UInt8(truncatingIfNeeded: 300)) }
func q282(_ p: UInt8, _ c: Bool) { use(UInt8(clamping: 300)) }
func q283(_ p: UInt8, _ c: Bool) { use(UInt8(exactly: 300)) }
func q284(_ p: UInt8, _ c: Bool) { use(Int8(200)) }  // no: integer literal '200' overflows when stored into 'Int8'
func q285(_ p: UInt8, _ c: Bool) { use(Int8(bitPattern: 200)) }
func q286(_ p: UInt8, _ c: Bool) { use(Int8(bitPattern: 256)) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q287(_ p: UInt8, _ c: Bool) { use(UInt8(300.0)) }  // no: invalid conversion: '300.0' overflows 'UInt8'
func q288(_ p: UInt8, _ c: Bool) { use(Int(1e30)) }  // no: invalid conversion: '1e30' overflows 'Int'
func q289(_ p: UInt8, _ c: Bool) { use(Int(1.5)) }
func q290(_ p: UInt8, _ c: Bool) { use(Int("9999999999999999999999")) }
func q291(_ p: UInt8, _ c: Bool) { use(UInt32(5000000000)) }  // no: integer literal '5000000000' overflows when stored into 'UInt32'
func q292(_ p: UInt8, _ c: Bool) { use(Int32(5000000000)) }  // no: integer literal '5000000000' overflows when stored into 'Int32'
func q293(_ p: UInt8, _ c: Bool) { use(UInt64(18446744073709551616)) }  // no: integer literal '18446744073709551616' overflows when stored into 'UInt64'
func q294(_ p: UInt8, _ c: Bool) { let x = 0xFFFFFFFFFFFFFFFF; use(x) }  // no: integer literal '18446744073709551615' overflows when stored into 'Int'
func q295(_ p: UInt8, _ c: Bool) { let x: Int = 0xFFFFFFFFFFFFFFFF; use(x) }  // no: integer literal '18446744073709551615' overflows when stored into 'Int'
func q296(_ p: UInt8, _ c: Bool) { let x: Int8 = 0xFF; use(x) }  // no: integer literal '255' overflows when stored into 'Int8'
func q297(_ p: UInt8, _ c: Bool) { let x: Int8 = 0b11111111; use(x) }  // no: integer literal '255' overflows when stored into 'Int8'
func q298(_ p: UInt8, _ c: Bool) { let x: Int8 = 0o377; use(x) }  // no: integer literal '255' overflows when stored into 'Int8'
func q299(_ p: UInt8, _ c: Bool) { let x: Int8 = -0x80; use(x) }
func q300(_ p: UInt8, _ c: Bool) { let x: Int8 = -0x81; use(x) }  // no: integer literal '-129' overflows when stored into 'Int8'
func q301(_ p: UInt8, _ c: Bool) { let x: Int8 = 1_2_8; use(x) }  // no: integer literal '128' overflows when stored into 'Int8'
func q302(_ p: UInt8, _ c: Bool) { let x: Float = 1e39; use(x) }
func q303(_ p: UInt8, _ c: Bool) { let x: Float = 3.5e38; use(x) }
func q304(_ p: UInt8, _ c: Bool) { let x: Float = 3.4028235e38; use(x) }
func q305(_ p: UInt8, _ c: Bool) { let x: Float = 3.4028236e38; use(x) }
func q306(_ p: UInt8, _ c: Bool) { let x: Float = 1e-46; use(x) }
func q307(_ p: UInt8, _ c: Bool) { let x: Float = 1e-50; use(x) }
func q308(_ p: UInt8, _ c: Bool) { let x: Float = 1e-40; use(x) }
func q309(_ p: UInt8, _ c: Bool) { let x: Double = 1e309; use(x) }
func q310(_ p: UInt8, _ c: Bool) { let x: Double = 1e-400; use(x) }
func q311(_ p: UInt8, _ c: Bool) { let x: Double = 1e-310; use(x) }
func q312(_ p: UInt8, _ c: Bool) { let x: Double = 4.9e-324; use(x) }
func q313(_ p: UInt8, _ c: Bool) { let x: Double = 1.7976931348623159e308; use(x) }
func q314(_ p: UInt8, _ c: Bool) { let x: Double = -1e309; use(x) }
func q315(_ p: UInt8, _ c: Bool) { let x = 1e309; use(x) }
func q316(_ p: UInt8, _ c: Bool) { use(Float(1e39)) }
func q317(_ p: UInt8, _ c: Bool) { use(Float(1e39 as Double)) }
func q318(_ p: UInt8, _ c: Bool) { let x: Float16 = 65520; use(x) }  // no: integer literal '65520' overflows when stored into 'Float16'
func q319(_ p: UInt8, _ c: Bool) { let x: Float16 = 65519; use(x) }
func q320(_ p: UInt8, _ c: Bool) { let x: Float16 = 65504; use(x) }
func q321(_ p: UInt8, _ c: Bool) { let x: Float16 = 65536; use(x) }  // no: integer literal '65536' overflows when stored into 'Float16'
func q322(_ p: UInt8, _ c: Bool) { let x: Float16 = 70000.0; use(x) }
func q323(_ p: UInt8, _ c: Bool) { let x: Float16 = 1e-9; use(x) }
func q324(_ p: UInt8, _ c: Bool) { let x: Float16 = 1e-7; use(x) }
func q325(_ p: UInt8, _ c: Bool) { let x: Float = 340282366920938463463374607431768211456; use(x) }  // no: integer literal '340282366920938463463374607431768211456' overflows when stored into 'Float'
func q326(_ p: UInt8, _ c: Bool) { let x: Float = 340282356779733661637539395458142568447; use(x) }
func q327(_ p: UInt8, _ c: Bool) { let x: Double = 0x1p1024; use(x) }
func q328(_ p: UInt8, _ c: Bool) { let x: Double = 0x1p-1080; use(x) }
func q329(_ p: UInt8, _ c: Bool) { let x: Float = 0x1p128; use(x) }
func q330(_ p: UInt8, _ c: Bool) { let x: Float = 0x1.fffffffp127; use(x) }
func q331(_ p: UInt8, _ c: Bool) { let x: Double = 9007199254740993; use(x) }
func q332(_ p: UInt8, _ c: Bool) { let x: Float = 16777217; use(x) }
func q333(_ p: UInt8, _ c: Bool) { let x: Double = 0x20000000000001; use(x) }
func q334(_ p: UInt8, _ c: Bool) { let x: Double = 0x3FFFFFFFFFFFFFF; use(x) }
func q335(_ p: UInt8, _ c: Bool) { func f(_ x: UInt8 = 256) { use(x) }; f() }  // no: integer literal '256' overflows when stored into 'UInt8'
func q336(_ p: UInt8, _ c: Bool) { func f(_ x: UInt8) { use(x) }; f(256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q337(_ p: UInt8, _ c: Bool) { func f(_ x: UInt8...) { use(x) }; f(1, 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q338(_ p: UInt8, _ c: Bool) { func f() -> UInt8 { 256 }; use(f()) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q339(_ p: UInt8, _ c: Bool) { func f() -> UInt8 { return 256 }; use(f()) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q340(_ p: UInt8, _ c: Bool) { let g: () -> UInt8 = { 256 }; use(g()) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q341(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 = 256 }; use(S()) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q342(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 }; use(S(a: 256)) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q343(_ p: UInt8, _ c: Bool) { struct S { static let a: UInt8 = 256 }; use(S.a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q344(_ p: UInt8, _ c: Bool) { struct S { lazy var a: UInt8 = 256 }; var s = S(); use(s.a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q345(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 { 256 } }; use(S().a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q346(_ p: UInt8, _ c: Bool) { enum E: UInt8 { case a = 255, b = 1 }; use(E.a) }
func q347(_ p: UInt8, _ c: Bool) { enum E { case a(UInt8) }; use(E.a(256)) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q348(_ p: UInt8, _ c: Bool) { var a: [UInt8] = [1]; a[0] = 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q349(_ p: UInt8, _ c: Bool) { var a: [UInt8] = [1]; a.append(256); use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q350(_ p: UInt8, _ c: Bool) { var a: UInt8 = 1; a = 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q351(_ p: UInt8, _ c: Bool) { let a = p as Any; use(a as? UInt8 == 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q352(_ p: UInt8, _ c: Bool) { let a = max(p, 256); use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q353(_ p: UInt8, _ c: Bool) { let a: UInt8 = max(1, 256); use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q354(_ p: UInt8, _ c: Bool) { let a: UInt8 = .init(256); use(a) }
func q355(_ p: UInt8, _ c: Bool) { let a = UInt8.init(256); use(a) }
func q356(_ p: UInt8, _ c: Bool) { let a: UInt8 = 256 as UInt8; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q357(_ p: UInt8, _ c: Bool) { let a: UInt8 = numericCast(256); use(a) }
func q358(_ p: UInt8, _ c: Bool) { let a = Optional<UInt8>.some(256); use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q359(_ p: UInt8, _ c: Bool) { let a: UInt8 = c ? 1 : 256; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q360(_ p: UInt8, _ c: Bool) { let a: UInt8 = if c { 1 } else { 256 }; use(a) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q361(_ p: UInt8, _ c: Bool) { for i in (0 as UInt8)..<256 { use(i) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q362(_ p: UInt8, _ c: Bool) { for i: UInt8 in [1, 256] { use(i) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q363(_ p: UInt8, _ c: Bool) { for i in stride(from: p, to: 256, by: 1) { use(i) } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q364(_ p: UInt8, _ c: Bool) { while p < 256 { use(p); break } }  // no: integer literal '256' overflows when stored into 'UInt8'
func q365(_ p: UInt8, _ c: Bool) { guard p < 256 else { return }; use(p) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q366(_ p: UInt8, _ c: Bool) { let a = -(-128 as Int8); use(a) }  // open, no: arithmetic operation '0 - -128' (on signed 8-bit integer type) results in an overflow
func q367(_ p: UInt8, _ c: Bool) { let m: Int8 = -128; use(-m) }  // open, no: arithmetic operation '0 - -128' (on signed 8-bit integer type) results in an overflow
func q368(_ p: UInt8, _ c: Bool) { let m: Int8 = -128; use(abs(m)) }
func q369(_ p: UInt8, _ c: Bool) { let m: Int8 = -128; use(m.magnitude) }
func q370(_ p: UInt8, _ c: Bool) { let a: UInt8 = 0; use(~a + 1) }  // open, no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q371(_ p: UInt8, _ c: Bool) { let a: UInt8 = 255; use(a | 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q372(_ p: UInt8, _ c: Bool) { let a: UInt8 = 255; use(a & 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q373(_ p: UInt8, _ c: Bool) { let a: UInt8 = 16; use(a.addingReportingOverflow(255)) }
func q374(_ p: UInt8, _ c: Bool) { let a: UInt8 = 16; use(a.multipliedReportingOverflow(by: 16)) }
func q375(_ p: UInt8, _ c: Bool) { let a: UInt8 = 16; use(a &* 16) }
func q376(_ p: UInt8, _ c: Bool) { if false { use(9223372036854775807 + 1) } }
func q377(_ p: UInt8, _ c: Bool) { if false { let x: UInt8 = 256; use(x) } }  // open, yes
func q378(_ p: UInt8, _ c: Bool) { return; use(9223372036854775807 + 1) }
func q379(_ p: UInt8, _ c: Bool) { return; let x: UInt8 = 256; use(x) }  // open, yes
func q380(_ p: UInt8, _ c: Bool) { if true { return }; let x: UInt8 = 256; use(x) }  // open, yes
func q381(_ p: UInt8, _ c: Bool) { let f = 2147483648; use(Int32(f)) }
func q382(_ p: UInt8, _ c: Bool) { let f: Int64 = 2147483648; use(Int32(f)) }
func q383(_ p: UInt8, _ c: Bool) { let f: UInt64 = 18446744073709551615; use(Int(f)) }
func q384(_ p: UInt8, _ c: Bool) { let f: UInt64 = 18446744073709551615; use(Int64(bitPattern: f)) }
func q385(_ p: UInt8, _ c: Bool) { use(Int.max + 1) }  // open, no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q386(_ p: UInt8, _ c: Bool) { use(Int8.max + 1) }  // open, no: arithmetic operation '127 + 1' (on type 'Int8') results in an overflow
func q387(_ p: UInt8, _ c: Bool) { use(Int.min - 1) }  // open, no: arithmetic operation '-9223372036854775808 - 1' (on type 'Int') results in an overflow
func q388(_ p: UInt8, _ c: Bool) { use(UInt8.max + 1) }  // open, no: arithmetic operation '255 + 1' (on type 'UInt8') results in an overflow
func q389(_ p: UInt8, _ c: Bool) { use(-Int.min) }  // open, no: arithmetic operation '0 - -9223372036854775808' (on signed 64-bit integer type) results in an overflow
func q390(_ p: UInt8, _ c: Bool) { use(arg() + 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q391(_ p: UInt8, _ c: Bool) { use(Character("a") == "b" ? UInt8(1) : 256) }  // no: integer literal '256' overflows when stored into 'UInt8'
func q392(_ p: UInt8, _ c: Bool) { let d = 86400 * 365 * 1000 * 1000 * 1000 * 1000; use(d) }  // no: arithmetic operation '31536000000000000 * 1000' (on type 'Int') results in an overflow
func q393(_ p: UInt8, _ c: Bool) { let d = 1_000_000_000 * 1_000_000_000 * 1_000_000_000; use(d) }  // no: arithmetic operation '1000000000000000000 * 1000000000' (on type 'Int') results in an overflow
func q394(_ p: UInt8, _ c: Bool) { let d: Int32 = 100000 * 100000; use(d) }  // no: arithmetic operation '100000 * 100000' (on type 'Int32') results in an overflow
func q395(_ p: UInt8, _ c: Bool) { let d: Double = 1e200 * 1e200; use(d) }
func q396(_ p: UInt8, _ c: Bool) { let d: Double = 1000000000000 * 1000000000000; use(d) }
func q397(_ p: UInt8, _ c: Bool) { let x: Int128 = 1 << 127; use(x) }
func q398(_ p: UInt8, _ c: Bool) { let x: UInt128 = 1 << 128; use(x) }
func q399(_ p: UInt8, _ c: Bool) { func g<T: FixedWidthInteger>(_ t: T) { let x: T = 256; use(x) }; g(p) }
func q400(_ p: UInt8, _ c: Bool) { func g<T: ExpressibleByIntegerLiteral>(_ t: T) { let x: T = 99999999999999999999999; use(x) }; g(1) }
func q401(_ p: UInt8, _ c: Bool) { struct N: ExpressibleByIntegerLiteral { init(integerLiteral v: UInt8) { use(v) } }; let n: N = 256; use(n) }  // no: integer literal '256' overflows when stored into 'N'
func q402(_ p: UInt8, _ c: Bool) { struct N: ExpressibleByIntegerLiteral { init(integerLiteral v: Int) { use(v) } }; let n: N = 9223372036854775808; use(n) }  // no: integer literal '9223372036854775808' overflows when stored into 'N'
func q403(_ p: UInt8, _ c: Bool) { struct N: ExpressibleByFloatLiteral { init(floatLiteral v: Float) { use(v) } }; let n: N = 1e39; use(n) }
func q404(_ p: UInt8, _ c: Bool) { let x: Any = 9223372036854775808; use(x) }  // no: integer literal '9223372036854775808' overflows when stored into 'Int'
func q405(_ p: UInt8, _ c: Bool) { let x: Any = 9223372036854775808 as UInt; use(x) }
func q406(_ p: UInt8, _ c: Bool) { let x: CChar = 200; use(x) }  // no: integer literal '200' overflows when stored into 'CChar' (aka 'Int8')
func q407(_ p: UInt8, _ c: Bool) { let x: Unicode.Scalar = "a"; use(x.value + 4294967295) }
func q408(_ p: UInt8, _ c: Bool) { let t = (a: 200 as UInt8, b: 100 as UInt8); use(t.a + t.b) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q409(_ p: UInt8, _ c: Bool) { struct S { let a: UInt8 = 200 }; let s = S(); use(s.a + 100) }
func q410(_ p: UInt8, _ c: Bool) { struct S { var a: UInt8 }; let s = S(a: 200); use(s.a + 100) }
func q411(_ p: UInt8, _ c: Bool) { let a: UInt8 = c ? 200 : 200; use(a + 100) }
func q412(_ p: UInt8, _ c: Bool) { let a: UInt8 = c ? 200 : 210; use(a + 100) }
func q413(_ p: UInt8, _ c: Bool) { let a: UInt8; if c { a = 200 } else { a = 200 }; use(a + 100) }
func q414(_ p: UInt8, _ c: Bool) { let a: UInt8? = 200; use(a! + 100) }
func q415(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; let b = a; let d = b; use(d + 100) }  // no: arithmetic operation '200 + 100' (on type 'UInt8') results in an overflow
func q416(_ p: UInt8, _ c: Bool) { defer { use(9223372036854775807 + 1) }; use(1) }  // no: arithmetic operation '9223372036854775807 + 1' (on type 'Int') results in an overflow
func q417(_ p: UInt8, _ c: Bool) { func t() -> Bool { true }; use(t() && 9223372036854775807 + 1 > 0) }  // no: arithmetic operation '9223372036854775807 + 1' (on signed 64-bit integer type) results in an overflow
func q418(_ p: UInt8, _ c: Bool) { assert(9223372036854775807 + 1 > 0) }  // no: arithmetic operation '9223372036854775807 + 1' (on signed 64-bit integer type) results in an overflow
func q419(_ p: UInt8, _ c: Bool) { let a: UInt8 = 200; assert(a + 100 > 0) }  // no: arithmetic operation '200 + 100' (on unsigned 8-bit integer type) results in an overflow
func q420(_ p: UInt8, _ c: Bool) { let i = 5; use(i / (5 - 5)) }  // no: division by zero
func q421(_ p: UInt8, _ c: Bool) { let i = 5 - 5; use(10 / i) }  // no: division by zero
func q422(_ p: UInt8, _ c: Bool) { let i = 2; use(1 << (i * 32)) }
