import AppKit
let notes = Notes(frame: CGRect(x: 0, y: 0, width: 40, height: 30))
notes.string = "abc"
print(level(notes), visible(notes).size, union(notes).isEmpty, asked(notes)(), notes.twice(), notes[keyPath: path()].width)
print(maybe(notes) as Any, maybeVisible(notes)?.height as Any, maybeUnion(notes) == nil)
