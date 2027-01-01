func describe<S: Source>(_ source: S, _ value: S.Output) -> String {
    "\(S.Output.self) \(value.weight)"
}

func read<S: Stable>(_ source: S) -> String {
    describe(source, source)
}
