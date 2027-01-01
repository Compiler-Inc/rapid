func bad(_ pickFirst: Bool, _ fn: () -> Void) -> () -> Void {
    return pickFirst ? { fn() } : { fn() }
}
