struct C10: CustomReflectable { var customMirror: Mirror { Mirror(self, children: ["a": 1, "b": "x"], displayStyle: .set) } }
struct D10: CustomStringConvertible, CustomDebugStringConvertible { var description: String { "desc" }; var debugDescription: String { "dbg" } }
class Base10: CustomReflectable { var x = 1; var customMirror: Mirror { Mirror(self, children: ["zz": x]) } }
class Derived10: Base10 { var y = 2; override var customMirror: Mirror { Mirror(self, children: ["y": y], ancestorRepresentation: .generated) } }
struct T10: TextOutputStreamable { func write<S: TextOutputStream>(to s: inout S) { s.write("streamed") } }
func runMirrorCustom() { dump(C10()); print(C10()); print(D10(), [D10()], Optional(D10()) as Any); debugPrint(D10()); let m = Mirror(reflecting: Derived10()); print(m.children.count, m.superclassMirror!.children.first!); print(T10(), String(describing: T10()), String(reflecting: T10()))
  print(Mirror(reflecting: (a: [1, 2], 3)).descendant("a", 1)!) }
