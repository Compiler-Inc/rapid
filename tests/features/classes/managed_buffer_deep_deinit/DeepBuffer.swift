public struct DeepHeader {
    public var childCount: Int
    public var tag: Int
}

public enum DeepError: Error, Equatable {
    case boom(Int)
}

public final class DeepNode: ManagedBuffer<DeepHeader, DeepNode> {
    public static func make(child: DeepNode?, tag: Int) -> DeepNode {
        let count = child == nil ? 0 : 1
        let node = create(minimumCapacity: count) { _ in
            DeepHeader(childCount: count, tag: tag)
        } as! DeepNode
        if let child = child {
            node.withUnsafeMutablePointerToElements { elems in
                elems.initialize(to: child)
            }
        }
        return node
    }

    deinit {
        return self.withUnsafeMutablePointerToElements { elems in
            elems.deinitialize(count: header.childCount)
        }
    }
}

public func runDeepManagedBuffer() -> String {
    var root: DeepNode? = DeepNode.make(child: nil, tag: 0)
    for i in 1...5000 {
        root = DeepNode.make(child: root, tag: i)
    }

    let bumpedTag: Int = root!.withUnsafeMutablePointerToHeader { hdr in
        hdr.pointee.tag += 7
        return hdr.pointee.tag
    }

    var elemErr = 0
    do {
        try root!.withUnsafeMutablePointerToElements { (_: UnsafeMutablePointer<DeepNode>) throws(DeepError) -> Void in
            throw DeepError.boom(11)
        }
    } catch {
        switch error {
        case .boom(let v):
            elemErr = v
        }
    }

    var hdrErr = 0
    do {
        try root!.withUnsafeMutablePointerToHeader { (_: UnsafeMutablePointer<DeepHeader>) throws(DeepError) -> Void in
            throw DeepError.boom(22)
        }
    } catch {
        switch error {
        case .boom(let v):
            hdrErr = v
        }
    }

    // Releases all 5,000 nested ManagedBuffer nodes recursively through deinit.
    root = nil
    return "\(bumpedTag):\(elemErr):\(hdrErr):freed"
}
