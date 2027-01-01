func label(_ model: Model) -> String { model.name + model.title + "\(model.double(model.tally.number))" }
func text(_ card: Card) -> String { "\(card.width) \(card.color) \(card.watched)" }

func changed(_ card: Card) -> Card {
    var card = card
    card.width += 5
    card.width = card.width * 2
    card.watched = 7
    return card
}

func waits(_ model: Model, _ card: Card) async -> String {
    let grown = await model.grow()
    return "\(grown) \(await model.count + model.name.count) \(await card.area + card.width)"
}
