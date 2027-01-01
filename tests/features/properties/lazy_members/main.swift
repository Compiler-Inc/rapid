let trace = Trace()
let archive = Archive(trace: trace, base: 7)
print(trace.steps)
archive.base = 9
print(readTwice(archive), trace.steps)
archive.base = 50
print(archive.index, archive.names, trace.steps)
archive.names.append("added")
print(archive.names, trace.steps)
archive.index = -4
print(readTwice(archive))
var shelf = Shelf(width: 3, trace: trace)
print(capacity(&shelf), capacity(&shelf), shelf.width, trace.steps)
