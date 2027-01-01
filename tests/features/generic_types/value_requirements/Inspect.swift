func describeShelves() {
    print(_typeName(Rack<3, 5>.Group.self, qualified: true))
    print(_typeName(Rack<6, 6>.Square.self, qualified: true))
    print(_typeName(Shelf<0>.Empty.self, qualified: true))
    print(_typeName(Store<Int, 4>.Index.self, qualified: true))
    let shape: Any.Type = Rack<6, 6>.Square.self
    print(shape == Rack<6, 6>.Square.self, shape == Rack<7, 7>.Square.self)
}

func inspectRack(_ value: Any) {
    print(value is any EqualSides, value is any ThreeRows)
}
