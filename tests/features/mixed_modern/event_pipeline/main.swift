let items: [Reading] = [
    .amount(30, source: "west"),
    .correction(0.5),
    .amount(12, source: "east"),
    .amount(-5, source: "west"),
    .correction(3),
    .amount(100, source: "north"),
]
print(await runPipeline(items, waitingFor: 40))
print(await runPipeline(items + [.stop, .amount(7000, source: "late")], waitingFor: 137))
print(await runPipeline([.amount(1, source: "only")], waitingFor: -6))
