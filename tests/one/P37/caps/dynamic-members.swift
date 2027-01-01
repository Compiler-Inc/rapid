@dynamicMemberLookup
struct Bag {
    subscript(dynamicMember name: String) -> Int { return name.count }
}
func size(_ bag: Bag) -> Int { return bag.apple }
