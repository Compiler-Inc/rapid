import AppKit

@MainActor func useScreens() {
    let plain = Plain()
    say("\(plain.count) \(plain.isViewLoaded)")
    say("\(Named(text: "a").text) \(Lowest(text: "b").text) \(Lowest(text: "c").label)")
    say("\(Bare().made) \(Bare(frame: NSRect(x: 1, y: 2, width: 3, height: 4)).frame.width)")
    let button = Pressed(title: "go", target: nil, action: nil)
    say("\(button.title) \(button.presses) \(type(of: button))")
}
