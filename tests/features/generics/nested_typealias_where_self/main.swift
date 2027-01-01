protocol FieldGroup {}
protocol Record {
    associatedtype IDValue
}
struct Relation<From: Record, To: Record> where From.IDValue: FieldGroup {}
extension Record {
    typealias ChildList<To> = Relation<Self, To> where To: Record, Self.IDValue: FieldGroup
}
print("ok")
