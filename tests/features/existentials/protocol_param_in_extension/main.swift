let sink = ConsoleSink(name: "out")
print(sink.forwardExistential(sink))
print(sink.forwardComposition(sink))
