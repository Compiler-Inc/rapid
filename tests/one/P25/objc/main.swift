import Foundation
func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, both.count, ours._kvcKeyPathString ?? "-", root[keyPath: ours])
}
let part = Part()
same("plain", plain(), \Part.plain, part)
same("made", made(), \Part.made, part)
same("isOn", isOn(), \Part.isOn, part)
same("last", last(), \Part.last, part)
same("held", held(), \Holder.part.made, Holder(part: part))
part[keyPath: plain()] = 5
part[keyPath: last()] = 8
part[keyPath: made()] = 90
Holder(part: part)[keyPath: held()] = 10
print(part.plain, part.last)
