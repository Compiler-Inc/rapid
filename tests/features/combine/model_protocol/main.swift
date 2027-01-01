import Combine

func changes<M: Model>(of model: M, _ inputs: [M.Input]) -> Int {
    var count = 0
    let watch = model.objectWillChange.sink { count += 1 }
    for input in inputs { model.handle(input) }
    watch.cancel()
    return count
}

func clear<P: Plain>(_ model: P) { model.reset() }

let dial = Dial()
print(changes(of: dial, [1.5, 2]), dial.title)
clear(dial)
print(dial.title)
let label = Label()
print(changes(of: label, ["x", "y", "z"]), label.title)
