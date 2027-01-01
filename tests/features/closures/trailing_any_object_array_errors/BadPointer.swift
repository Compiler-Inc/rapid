import Foundation

func badExplicitNSObjectPointer(_ count: Int) -> [NSObject] {
    let items: [NSObject] = (0 ..< count).map { _ in NSObject() }
    return items.withUnsafeBufferPointer { buffer in
        NSArray(objects: buffer.baseAddress, count: buffer.count) as! [NSObject]
    }
}
