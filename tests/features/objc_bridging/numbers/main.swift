import Foundation

let sample = Sample(small: -100, wide: 5_000_000_000, ratio: 2.5, on: true)
for box in sample.boxes {
    print(views(of: box), "|", exact(box))
}
print(largest(sample.boxes) ?? 0, largest([]) == nil)
print((sample.bridged as? [NSNumber]) == sample.boxes)
print(exact(300), exact(127), exact(0), NSNumber(value: 3) == NSNumber(value: 3.0))
