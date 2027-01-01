struct `Ünï` { var `größe` = 1; var `class` = 2; var 名 = "x" }
enum `é` { case `default`, 日本(Int) }
struct `a b` { var `c d` = 1 }
func runUnicodeNames() { print(`Ünï`(), `é`.default, `é`.日本(1), type(of: `Ünï`()), `a b`()); for c in Mirror(reflecting: `Ünï`()).children { print(c.label!, c.value) }; print(_typeByName(_mangledTypeName(`Ünï`.self) ?? "") as Any) }
