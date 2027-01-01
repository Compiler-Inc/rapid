for value in [100, 200, -5, 70_000, -5_000_000_000] {
    let c = clamped(value)
    let t = truncated(value)
    print(value, exact(value))
    print(c.0, c.1, c.2, c.3, t.0, t.1, t.2, t.3)
}
print(signBits(-2), signBits(-128), signBits(9))
print(fromDouble(-7.9), fromDouble(1024), fromDouble(0.5))
print(inBase(255, 16) ?? -1, inBase(-10, 2) ?? -1, inBase(35, 36) ?? -1)
