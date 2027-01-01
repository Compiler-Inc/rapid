let model = Model()
let made = card(for: model)
made.binding.wrappedValue += 3
print(model.count, made.isLive)
print(type(of: Card.init))
