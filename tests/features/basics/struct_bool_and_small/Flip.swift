func flipped(_ f: Flags) -> Flags {
    return Flags(on: !f.on, level: f.level, total: f.total + 1, last: f.on)
}
