struct Menu {
    var guests: Int
    var special: String

    @ListBuilder
    var dishes: [String] {
        "soup for \(guests)"
        special
        "bread"
    }

    @ListBuilder
    func drinks(cold: Bool) -> [String] {
        let word = cold ? "iced" : "hot"
        word + " tea"
        "\(guests * 2) cups"
    }
}

func fullMenu(_ menu: Menu) -> String {
    return list("menu") {
        menu.dishes.joined(separator: "+")
        menu.drinks(cold: true).joined(separator: "+")
    }
}
