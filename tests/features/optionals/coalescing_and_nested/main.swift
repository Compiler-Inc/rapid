let log = Log()
let empty = Settings(volume: nil, theme: nil, overrides: [])
let user = Settings(volume: 80, theme: "dark", overrides: [4, nil, -6])
print(volume(user, empty, log), log.lines)
print(volume(empty, user, log), log.lines)
print(volume(empty, empty, log), log.lines)
print(theme(user), "|", theme(empty))
for index in 0..<4 {
    let found = entry(at: index, in: user)
    print(explain(found), flatten(found) ?? 1000)
}
