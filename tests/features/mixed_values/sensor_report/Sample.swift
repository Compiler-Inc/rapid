enum Quality: UInt8 {
    case poor = 10
    case fair = 20
    case good = 200
}

struct Sample {
    var time: Int32
    var value: Float
    var quality: Quality?
}

enum Command {
    case sample(Sample)
    case scale(Float)
    case skip
}

func decode(_ bytes: [UInt8]) -> [Command] {
    var commands: [Command] = []
    var index = 0
    while index + 3 < bytes.count {
        var word: UInt32 = 0
        for offset in 0..<4 {
            word = word << 8
            word |= UInt32(bytes[index + offset])
        }
        commands.append(Command(word: word))
        index += 4
    }
    return commands
}

extension Command {
    init(word: UInt32) {
        let low = Int8(truncatingIfNeeded: word)
        switch word >> 24 {
        case 1:
            let quality = Quality(rawValue: UInt8(truncatingIfNeeded: word >> 8))
            let time = Int32((word >> 16) & 0xFF) * 1000
            self = .sample(Sample(time: time, value: Float(low) / 4, quality: quality))
        case 2:
            self = .scale(Float(low))
        default:
            self = .skip
        }
    }
}
