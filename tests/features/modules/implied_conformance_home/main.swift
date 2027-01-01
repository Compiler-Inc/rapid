import Labels
import enum Values.Space
struct Bundle: Label {
    let entries: [Space.Value]
}
print(Bundle(entries: []).entries.count)
