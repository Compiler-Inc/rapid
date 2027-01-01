enum A4 { case a(UInt8), b(UInt16), c }; enum B4 { case x(AnyObject), y(AnyObject), z, w }; enum C4 { case one(Bool), two(Bool), three(Bool), f, g }
enum D4 { case s(String), i(Int), n }; enum F4 { case only(Int) }; enum G4 {}; enum H4 { case h }; struct St4 { var a = A4.c; var b = B4.z; var c = C4.g; var d = D4.n; var h = H4.h; var o: C4?? = nil }
func runEnumLayouts() { print(St4(), MemoryLayout<St4>.size); print([A4.a(1), .b(2), .c], [C4.one(true), .two(false), .three(true), .f, .g] as [C4?], [D4.s("a"), .i(-1), .n], F4.only(1), H4.h); dump(B4.w); dump(St4()) ; print(G4.self) }
