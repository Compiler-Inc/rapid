import SwiftUI

print(type(of: Badge(title: "New", color: .red).body))
let round = ring(), sharp = edge()
print(round.strokeStyle.lineWidth, round.style, round.isAntialiased)
print(sharp.strokeStyle.lineWidth, sharp.shape.inset, sharp.style)
print(MemoryLayout.size(ofValue: round), MemoryLayout.size(ofValue: sharp))
let box = CGRect(x: 0, y: 0, width: 40, height: 20)
print(capsule(2).path(in: box).boundingRect, type(of: capsule(1)))
print(Diamond().inset(by: 5).path(in: box).boundingRect)
