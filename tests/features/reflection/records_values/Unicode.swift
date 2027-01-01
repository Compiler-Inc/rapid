struct `Ünï` { var `größe` = 1; var `class` = 2; var 名 = "x" }; enum `é` { case `default`, 日本(Int) }
func valuesUnicode() -> [Any] { [`Ünï`(), `é`.default, `é`.日本(1)] }
func typesUnicode() -> [Any.Type] { [`Ünï`.self, `é`.self] }
