struct C22: CustomReflectable { var customMirror: Mirror { Mirror(self, children: ["a": 1, "b": "x"], displayStyle: .set) } }
struct D22: CustomStringConvertible, CustomDebugStringConvertible { var description: String { "desc" }; var debugDescription: String { "dbg" } }
func valuesCustoms() -> [Any] { [C22(), D22()] }
func typesCustoms() -> [Any.Type] { [] }
