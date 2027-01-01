protocol P: AnyObject {}
func label<T>(_ t: T) -> String { "value" }
func label<T>(_ t: T.Type) -> String { "type" }
func label(_ t: AnyClass) -> String { "class" }
print(label(P.self))
