func bare() -> Int {
    print(phase_name(.done) ?? "none", phase_name(.running) ?? "none")
    return (phase_name(.done) ?? "").count
}
