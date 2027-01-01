import Observation

func watch(_ name: String, _ read: () -> Void) {
    withObservationTracking(read) { print("\(name) changes") }
}

let model = Model()
print(model.status.text, model.failure.text, model.window.size, model.wide.size, model.limit)
print(model.names.keys.sorted(), model.ratio, model.pair, model.last == nil, model.isOver)
watch("status") { _ = model.status }
model.fail("no line")
print(model.status.text, model.calls, model.hidden.text)
watch("window") { _ = model.window.last }
model.window.last += 7
print(model.window.size)
watch("names") { _ = model.names }
model.names["c", default: []].append(9)
model.pair.1 = "two"
model.last = .wide
print(model.names["c"]!, model.pair, model.last!.size)
let other = Model(status: .busy, limit: 5)
print(other.status.text, other.limit, other.calls)
