@MainActor final class Ear: Listener { func heard(_ text: String) { print("heard", text) } }

let button = Button()
connect(button) { print($0) }
button.tap()
print(button.change(1), button.change(2), button.convert(3), try! button.throwing!(), button.other === button)
twice(button)
button.tap()
disconnect(button)
button.tap()
print(button.onTap == nil, button.change(2))
print(painted(Style(paint: nil) { "n\($0)" }, 1), painted(Style(paint: { $0 * 5 }) { "m\($0)" }, 2))
let screen = Screen(), ear = Ear()
screen.listener = ear
fill(screen) { print($0) }
screen.say("hello")
print(sum(screen))
