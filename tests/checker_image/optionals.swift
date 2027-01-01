struct Row { var id: String; var line: String? }
func other() -> Row? { nil }
let row = Row(id: "a", line: nil), number = 3, some: Int? = 4
let a = row.id != other()?.id
let b = row.id != row.line
let c = number != some
let d = [row].filter { $0.id != other()?.line }.count
let e = [1] != [2] && [number] != [some].last.map { [$0] }
let f = some != nil || number == some
