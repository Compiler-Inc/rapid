import SwiftUI

struct Mixer: View {
    @State private var level = 35
    @State private var name = "main"
    let step: Int

    init(step: Int) {
        self.step = step
    }

    var body: some View {
        VStack(spacing: 5) {
            Dial(value: $level, step: step)
            Color.blue.frame(width: CGFloat(level * 2), height: CGFloat(name.count))
        }
    }
}

struct Channel {
    var gain: Int
    var title: String
}

@MainActor
final class Desk {
    var channel = Channel(gain: 40, title: "drums")
    var writes = 0

    var gain: Binding<Int> {
        Binding(
            get: { self.channel.gain },
            set: { newValue in
                self.channel.gain = newValue
                self.writes += 1
            }
        )
    }

    var whole: Binding<Channel> {
        Binding(get: { self.channel }, set: { self.channel = $0 })
    }
}
