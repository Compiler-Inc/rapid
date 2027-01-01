import AppKit
import SwiftUI

print(paint(0.5).parts)
let maybe: Paint? = #colorLiteral(red: 1, green: 0, blue: 0.25, alpha: 0.5)
print(maybe!.parts)
let plain = #colorLiteral(red: 0.5, green: 0.25, blue: 0.75, alpha: 1)
print(parts(plain), #colorLiteral(red: 1, green: 0, blue: 0, alpha: 0.5).alphaComponent)
print(kind(#colorLiteral(red: 1, green: 0, blue: 0, alpha: 0.5)))
let several: [NSColor] = [#colorLiteral(red: 1, green: 0, blue: 0, alpha: 1), .white]
print(several.count, parts(several[0]))
let number = 3
let picture: Picture = #imageLiteral(resourceName: "drawing \(number)")
let place: Place = #fileLiteral(resourceName: "notes.txt")
print(picture.name, place.name)
let stop: NSImage = #imageLiteral(resourceName: "NSStopProgressTemplate")
print(stop.size.width > 0)
print(parts(NSColor(Color.light)), parts(NSColor(Color.slate)))
print(type(of: Color.moving))
