// One function to a line: each is compiled by itself, see ../fields/run.sh.
func f_n1a() -> Any.Type { typealias A = G<Int>.Con; return A.self }
func f_n1b() -> Any.Type { typealias A = [G<Int>.CC.D]; return A.self }
func f_n1c() -> Any.Type { typealias A = G<Int>.IO; return A.self }
func g_n1d<T: Hashable>(_ t: T) -> Any.Type { typealias A = [G<T>.Con]; return A.self }
func f_n1d() -> Any.Type { g_n1d("a") }
func f_n2a() -> Any.Type { typealias A = [C1<Int>.In]; return A.self }
func f_n2b() -> Any.Type { typealias A = C1<Int8>.Bi; return A.self }
func f_n2c() -> Any.Type { typealias A = [Measurement<UnitLength>.FormatStyle]; return A.self }
func f_n2d() -> Any.Type { typealias A = [Measurement<UnitLength>.AttributedStyle]; return A.self }
func f_n2e() -> Any.Type { typealias A = Measurement<UnitInformationStorage>.FormatStyle.ByteCount; return A.self }
func f_n3a() -> Any.Type { typealias A = D1<Int, String>.Ae; return A.self }
func f_n8a() -> Any.Type { return Box<(__shared K) -> Void>.self }
func f_n8b() -> Any.Type { return Optional<(__shared K) -> Void>.self }
func f_n8c() -> Any.Type { return Box<(K) -> Void>.self }
func f_n9a() -> Any.Type { return (any P).Type.self }
func f_n9b() -> Any.Type { typealias A = [(any P).Type]; return A.self }
func f_n9c() -> Any.Type { typealias A = (any P).Type; return A.self }
func f_n9d() -> Any.Type { return GP.self }
func f_n9e() -> Any.Type { return GPP.self }
func f_n9f() -> Any.Type { return GM.self }
func f_n9g() -> Any.Type { typealias A = P.Protocol; return A.self }
func f_n9h() -> Any.Type { return [(any P).Type].self }
func f_n9i() -> Any.Type { return [any P.Type].self }
func f_n9j() -> Any.Type { return (any P.Type).self }
func f_n9k() -> Any.Type { typealias A = [any P.Type]; return A.self }
func f_n9l() -> Any.Type { typealias A = (GP, GM); return A.self }
func f_n9m() -> Any.Type { return Box<GP>.self }
func f_n9n() -> Any.Type { typealias A = P.Protocol.Type; return A.self }
func f_n9o() -> Any.Type { typealias A = Any.Type; return A.self }
func f_n9p() -> Any.Type { typealias A = (Any).Type; return A.self }
func f_f5a() -> Any.Type { typealias A = OutG<String, [Int]>.Ex2<Bool>; return A.self }
func f_f5b() -> Any.Type { typealias A = OutG<S9, S9>.Mem; return A.self }
func h_f4b<each T>(_ o: Va<repeat each T>) {}
func f_f4b() -> Any.Type { Int.self }
