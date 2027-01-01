print(mark, changing, pair.first, nothing)
changing = Mark()
print(changing == mark, same(changing), seen())
print(made, made)
print(Holder.shared, Holder.pair.second, Holder.tag.kind(), tag.kind())
Holder.pair.first = mark
print(Holder.pair, MemoryLayout.size(ofValue: Holder.pair))
print(Mark.name)
let path = \Pair.first
print(pair[keyPath: path])
withUnsafePointer(to: &changing) { print($0.pointee) }
let own = Mark()
var several = [own, mark, Holder.shared]
several.append(contentsOf: [made])
print(several)
