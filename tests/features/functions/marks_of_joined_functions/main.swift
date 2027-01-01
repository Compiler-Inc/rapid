MainActor.assumeIsolated {
    for c in [true, false] {
        pairs(c, { print("s") }, { print("p") }, { print("a") }, { print("as") }, { throw Stop() }, { print("ats") }, { throw Stop() }, { print("t") })
    }
}
places({ print("s") }, { print("p") }, {}, nil, { print("aP") })
