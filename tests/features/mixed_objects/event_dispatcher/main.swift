let dispatcher = Dispatcher()
var plain: Listener? = Listener(label: "plain")
let numbers = NumberListener(label: "numbers")
_ = plain?.listen(to: "tick", on: dispatcher)
let tick = numbers.listen(to: "tick", on: dispatcher)
_ = numbers.listen(to: "tock", on: dispatcher)
_ = dispatcher.on("tock") { event in
    print("tock", event.hops, event.payload as? String ?? "no text")
    return false
}
print(tick, dispatcher.emit("tick", 40), dispatcher.emit("tick", "forty"), dispatcher.emit("none"))
print(dispatcher.emit("tock", -15), dispatcher.emit("tock", "late"), dispatcher.emit("tock"))
print(plain?.seen ?? [], numbers.seen, numbers.total)
plain = nil
print(dispatcher.emit("tick", 2))
dispatcher.off(tick)
print(dispatcher.emit("tick", 2), dispatcher.emit("tock", 2), numbers.total)
