import NumberText

func localKind<T: BinaryFloatingPoint>(_ value: T) -> String { "float" }
func localKind<T>(_ value: T) -> String { "other" }
func onlyFloat<T: BinaryFloatingPoint>(_ value: T) -> T { value }

let label: Caption = "[\(27)] \(1.25) \(19 as Double)"
print(label.text)
print(numberKind(16), numberKind(2.5), numberKind(7 as Double))
print(localKind(10), localKind(2.5), onlyFloat(4))
