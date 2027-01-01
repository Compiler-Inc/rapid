import SwiftUI

@MainActor
func run() {
    print(Panel(isOn: .constant(true), title: "x").shown)
    print(Panel(count: 2, isOn: .constant(false), title: "y").shown)
    print(Plain().shown)
    print(Plain(names: [], note: "n").shown)
    print(Plain(size: 8).shown)
    print(Hidden(title: "h").shown)
    print(Started(count: 1, text: "one").shown)
    print(Started(count: 5, text: "five").shown)
    print(Holder(value: 3, mark: "m").shown)
    print(Holder(value: "v", mark: "w").shown)
    print(Linked().link.wrappedValue, Linked().part.wrappedValue)
}

run()
