struct Tagged<Tag, Raw> {
    var raw: Raw
}

extension Tagged: Equatable where Raw: Equatable {}
