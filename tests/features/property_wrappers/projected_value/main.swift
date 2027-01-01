var note = Note(id: 31)
print(status(note))
note.rename(["first", "second", "a much longer title than before"])
note.weight = 8.25
print(status(note))
note.weight = -2
note.title = ""
print(status(note))
note.forget()
print(status(note), note.$title.last == nil)
