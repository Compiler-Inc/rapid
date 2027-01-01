struct L65 { lazy var v: Int = 3; var k = 2 }
func valuesTwoLazyStruct() -> [Any] { [L65()] }
func typesTwoLazyStruct() -> [Any.Type] { [L65.self] }
