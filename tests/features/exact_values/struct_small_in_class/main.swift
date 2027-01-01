let cell = Cell(mark: Mark(row: -2, bold: true), next: true, tail: 77)
let old = change(cell, to: Mark(row: 300, bold: false))
print(old.row, old.bold, cell.mark.row, cell.mark.bold, cell.next, cell.tail)
