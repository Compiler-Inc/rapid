struct Ring<Element: ~Copyable>: ~Copyable {
  private let buffer: UnsafeMutableBufferPointer<Element>
  let count: Int

  init(_ first: consuming Element, _ second: consuming Element) {
    let raw = UnsafeMutableBufferPointer<Element>.allocate(capacity: 2)
    raw.baseAddress!.initialize(to: first)
    raw.baseAddress!.advanced(by: 1).initialize(to: second)
    self.buffer = raw
    self.count = 2
  }

  deinit {
    buffer.deinitialize()
    buffer.deallocate()
  }

  subscript(position: Int) -> Element {
    @_transparent
    @_unsafeSelfDependentResult
    borrow {
      return buffer.baseAddress!.advanced(by: position).pointee
    }
  }
}

extension Ring: Equatable where Element: Equatable & ~Copyable {}

extension Ring where Element: Equatable & ~Copyable {
  static func ==(left: borrowing Self, right: borrowing Self) -> Bool {
    guard left.count == right.count else { return false }
    for i in 0 ..< left.count {
      guard left[i] == right[i] else { return false }
    }
    return true
  }
}

extension Ring: Hashable where Element: Hashable & ~Copyable {}

extension Ring where Element: Hashable & ~Copyable {
  func hash(into hasher: inout Hasher) {
    hasher.combine(count)
    for i in 0 ..< count {
      hasher.combine(self[i])
    }
  }
}

struct Token: ~Copyable {
  let id: Int
}

extension Token: Equatable {
  static func ==(lhs: borrowing Self, rhs: borrowing Self) -> Bool {
    lhs.id == rhs.id
  }
}

extension Token: Hashable {
  func hash(into hasher: inout Hasher) {
    hasher.combine(id)
  }
}

func runConditionalHashableBorrowEq() -> String {
  let a = Ring(1, 2)
  let b = Ring(1, 2)
  let c = Ring(1, 3)
  let t1 = Ring(Token(id: 7), Token(id: 9))
  let t2 = Ring(Token(id: 7), Token(id: 9))
  let t3 = Ring(Token(id: 7), Token(id: 8))
  return "\(a == b),\(a == c),\(a.hashValue == b.hashValue),\(a.hashValue != c.hashValue)|\(t1 == t2),\(t1 == t3),\(t1.hashValue == t2.hashValue),\(t1.hashValue != t3.hashValue)"
}
