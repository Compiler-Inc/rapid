let plain = Draft()
let custom = Draft(flag: true, title: "plan", score: -4, parent: 6)
for draft in [plain, custom] {
    var edited = edit(draft)
    print(edited.flag, edited.title, edited.score, edited.parent ?? -1)
    print(edited.$title, edited.$score, depth(edited), depth(draft))
    edited.undoTitle()
    print(edited.title, edited.$title)
}
