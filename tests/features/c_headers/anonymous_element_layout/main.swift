import Records
var table = Table()
table.rows = 3
print(table.rows, MemoryLayout<Table>.size, MemoryLayout<Table>.alignment)
