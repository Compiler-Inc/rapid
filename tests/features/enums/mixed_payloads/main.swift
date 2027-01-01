for event in makeEvents() {
    print(text(event), "|", text(doubled(event)))
}
var current = Event.message("a message that does not fit in fifteen bytes")
let old = current
current = .resize(7, false, -8)
print(text(old))
print(text(current))
