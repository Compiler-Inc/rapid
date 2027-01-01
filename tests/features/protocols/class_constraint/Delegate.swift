protocol Reporter: class {
    var level: Int { get }
}

final class Recorder: Reporter {
    let level: Int
    init(_ value: Int) { level = value }
}

final class Channel {
    weak var reporter: Reporter?
    var level: Int { reporter?.level ?? -1 }
}

func connect(_ channel: Channel) {
    let recorder = Recorder(11)
    channel.reporter = recorder
    withExtendedLifetime(recorder) { print(channel.level) }
}
