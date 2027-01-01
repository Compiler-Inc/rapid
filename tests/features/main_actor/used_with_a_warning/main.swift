import Foundation

func layOut() -> String {
    let sheet = Sheet.plain()
    sheet.grow()
    sheet.width += 5
    return sheet.rename("wide") + " " + sheet.text + " \(Panel.made)"
}

func turnFromOutside(_ model: Model) -> Void {
    perform { model.turn() }
}

#if swift(>=6)
func later(_ sheet: Sheet) async -> String { await sheet.text }
#else
/// One that can wait goes to the actor without a word.
func later(_ sheet: Sheet) async -> String { sheet.text }
#endif

print(layOut())
let model = Model()
model.start()
turnFromOutside(model)
print(model.turns)
let sheet = Sheet()
print(await later(sheet))
