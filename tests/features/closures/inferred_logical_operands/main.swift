struct Flag { let active: Bool }

func inspect(_ flags: [Flag]) {
    let some = flags.reduce(false) { $0 || $1.active }
    let all = flags.reduce(true) { $0 && $1.active }
    print(some, all)
}

inspect([Flag(active: true), Flag(active: false)])
inspect([])
