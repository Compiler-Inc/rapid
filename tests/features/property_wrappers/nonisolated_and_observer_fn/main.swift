@MainActor func run() {
    let holder = Holder()
    print("class:", holder.updateAndRead(7))
    print("struct:", Boxed().read())
    var obs = Observed()
    obs.plain = 2
    obs.returning = 3
    obs.returning = -1
    for line in obs.log {
        print(line)
    }
}
await run()
