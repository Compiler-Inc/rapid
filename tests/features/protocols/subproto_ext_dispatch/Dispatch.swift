protocol A { func f() -> String }
protocol B: A {}
extension A { func f() -> String { "A" } }
extension B { func f() -> String { "B" } }
struct S1: B {}
struct S2: B { func f() -> String { "S2" } }
func ga<T: A>(_ x: T) -> String { x.f() }
func gb<T: B>(_ x: T) -> String { x.f() }

protocol DA { func tag() -> String }
protocol DB: DA {}
protocol DC: DA {}
protocol DD: DB, DC {}
extension DB { func tag() -> String { "B" } }
extension DC { func tag() -> String { "C" } }
extension DD { func tag() -> String { "D" } }
struct D1: DD {}
struct D2: DD { func tag() -> String { "S2" } }
func asA(_ x: any DA) -> String { x.tag() }
func asB(_ x: any DB) -> String { x.tag() }
func asC(_ x: any DC) -> String { x.tag() }
func asD(_ x: any DD) -> String { x.tag() }
func gd<T: DD>(_ x: T) -> String { x.tag() }
