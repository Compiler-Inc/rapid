print(
    runNoEsc { 4 },
    runSendableNoEsc { 5 },
    readForced(Note(text: "abcd")),
    readOptional(Note(text: "xy")) ?? -1,
    readOptional(nil) ?? -1,
    passForcedNote(Note(text: "123456789"))
)
