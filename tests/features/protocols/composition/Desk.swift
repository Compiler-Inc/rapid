typealias Host = Badged & Greeting

func checkIn(_ visitor: String, with host: any Badged & Greeting) -> String {
    return "\(host.badge): " + host.greet(visitor)
}

func badgeOnly(_ person: any Badged) -> Int {
    return person.badge * 2
}

func lowest(_ hosts: [any Host]) -> (any Host)? {
    var best: (any Host)?
    for host in hosts {
        if let current = best, current.badge <= host.badge {
            continue
        }
        best = host
    }
    return best
}
