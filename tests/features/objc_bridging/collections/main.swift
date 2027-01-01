import Foundation

let array = boxed([31, -4, 500])
print(array.count, array.object(at: 2), array.contains(-4), (array as? [Int])?.last ?? 0, array as? [String] == nil)
let mutable = NSMutableArray(array: array)
mutable.add("tail")
mutable.removeObject(at: 0)
print(mutable.count, array.count, kinds(in: mutable))
print(kinds(in: mixedRow(name: "oak", count: 6, ratio: 0.75)))
let table = boxed(["a": 1.5, "b": -10, "c": 40.25])
print(table.count, table["b"] ?? "none", total(table), total(["a": "x"] as NSDictionary))
print(((table.allKeys as? [String]) ?? []).sorted())
print(utf16Length("naïve \u{1F600}"), middle(of: "abcdefghi" as NSString), middle(of: ""))
