func takeDefaultInt(_ x: Int) {}
func badForceDefaultInt(_ x: borrowing Int?) { takeDefaultInt(x!) }
