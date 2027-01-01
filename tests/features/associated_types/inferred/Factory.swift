func runAll<M: Machine>(_ machine: M, _ inputs: [M.Input]) -> [M.Output] {
    var outputs: [M.Output] = []
    for input in inputs {
        outputs.append(machine.run(input))
    }
    return outputs
}

func slipLines(_ names: [String], code: Int8) -> [String] {
    let slips = runAll(Stamper(code: code), names)
    return runAll(Printer(header: "slip"), slips)
}
