let base = Version(major: 2, minor: 9, name: "b")
let others = [
    Version(major: 2, minor: 10, name: "a"),
    Version(major: 1, minor: 90, name: "z"),
    Version(major: 2, minor: 9, name: "b"),
    Version(major: 2, minor: 9, name: "c"),
]
for other in others {
    print(isOlder(base, other), isOlder(other, base), isSame(base, other))
}
print(quadrant(0, 0), quadrant(-4, 0), quadrant(0, -8), quadrant(6, 2))
print(quadrant(-5, -5), quadrant(-5, 7))
print(play(true, true), play(true, false), play(false, true), play(false, nil), play(true, nil))
