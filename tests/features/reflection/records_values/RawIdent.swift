struct `a b` { var `c d` = 1 }; enum `x+y` { case `1st`, `two words`(Int) }
func valuesRawIdent() -> [Any] { [`a b`(), `x+y`.`1st`, `x+y`.`two words`(1)] }
func typesRawIdent() -> [Any.Type] { [`a b`.self, `x+y`.self] }
