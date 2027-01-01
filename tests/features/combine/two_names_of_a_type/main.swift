let model = Model()
let token = model.objectWillChange.sink { print("changes") }
model.name = "c"
model.count += 1
print(model.name, model.count, changes(of: model), model.change == nil)
let seen = Seen()
let other = seen.objectWillChange.sink { print("seen") }
seen.text += "d"
print(seen.text, seen.total)
token.cancel()
other.cancel()
