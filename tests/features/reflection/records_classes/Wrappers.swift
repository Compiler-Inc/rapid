@propertyWrapper struct W21<T> { var wrappedValue: T; var projectedValue: Int { 1 } }
struct S21 { @W21 var a: Int = 1; @W21 var b: String = "x"; var c = true }
func valuesWrappers() -> [Any] { [S21()] }
func typesWrappers() -> [Any.Type] { [S21.self, W21<Int>.self] }
