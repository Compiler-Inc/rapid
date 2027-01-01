let sink = MemorySink()
emitExistential(sink)
emitGeneric(sink)
print(String(decoding: sink.data, as: UTF8.self))

let writer = ListWriter()
emitObjectWriter(writer)
emitObjectWriterGen(writer)
print(writer.log.joined(separator: ","))
