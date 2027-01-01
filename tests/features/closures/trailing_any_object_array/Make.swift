import Foundation

public func makeObjects(_ count: Int) -> [NSObject] {
    (0 ..< count)
        .map { _ in NSObject() }
        .withUnsafeBufferPointer { buffer in
            NSArray(objects: buffer.baseAddress, count: buffer.count) as! [NSObject]
        }
}
