public func sliceInit(_ buf: UnsafeMutableBufferPointer<Int>, _ lo: Int, _ hi: Int, _ src: [Int]) -> Int {
    buf[lo..<hi].initialize(fromContentsOf: src)
}

public func sliceUpdate(_ buf: UnsafeMutableBufferPointer<Int>, _ lo: Int, _ hi: Int, _ src: [Int]) -> Int {
    buf[lo..<hi].update(fromContentsOf: src)
}

public func sliceMoveInit(_ dst: UnsafeMutableBufferPointer<Int>, _ lo: Int, _ hi: Int,
                          _ src: UnsafeMutableBufferPointer<Int>) -> Int {
    dst[lo..<hi].moveInitialize(fromContentsOf: src)
}

public func sliceMoveInitSlice(_ dst: UnsafeMutableBufferPointer<Int>, _ lo: Int, _ hi: Int,
                               _ src: Slice<UnsafeMutableBufferPointer<Int>>) -> Int {
    dst[lo..<hi].moveInitialize(fromContentsOf: src)
}

public func sliceMoveUpdate(_ dst: UnsafeMutableBufferPointer<Int>, _ lo: Int, _ hi: Int,
                            _ src: UnsafeMutableBufferPointer<Int>) -> Int {
    dst[lo..<hi].moveUpdate(fromContentsOf: src)
}

public func sliceRawMove(_ dst: UnsafeMutableRawBufferPointer, _ byteLo: Int, _ byteHi: Int,
                         _ src: UnsafeMutableBufferPointer<Int>) -> UnsafeMutableBufferPointer<Int> {
    dst[byteLo..<byteHi].moveInitializeMemory(as: Int.self, fromContentsOf: src)
}

public struct Wrap<Base> {
    public var x: Int
    public init(x: Int) { self.x = x }
}

public struct Target {
    public var v: Int
    public init(rebasing w: Wrap<Target>) { self.v = w.x + 10 }
    public static func tag() -> Int { 77 }
}

public typealias TargetAlias = Target

public struct Box<E> {
    public var v: E
    public init(from e: E) { self.v = e }
}

public struct Adder {
    public var add: Int
    public init(add: Int) { self.add = add }
    public func callAsFunction(_ x: Int) -> Int { x + add }
}

public extension Wrap where Base == Target {
    func makeDirect() -> Base { Base(rebasing: self) }
    func makeDotInit() -> Base { Base.init(rebasing: self) }
    func readTag() -> Int { Base.tag() }
}

public extension Wrap where Base == TargetAlias {
    func makeViaAlias() -> Base { Base(rebasing: self) }
}

public extension Wrap {
    func makeBox<E>(_ e: E) -> Base where Base == Box<E> { Base(from: e) }
    func makeBoxDotInit<E>(_ e: E) -> Base where Base == Box<E> { Base.init(from: e) }
}

public extension Wrap where Base == (Int) -> Int {
    func invokeFn(_ f: Base) -> Int { f(x) }
}

public extension Wrap where Base == Adder {
    func invokeCallable(_ c: Base) -> Int { c(x) }
}

public extension Wrap where Base == [Int] {
    func makeArray() -> Base { Base(repeating: x, count: 3) }
}

public extension Wrap where Base == Int {
    func makeInt() -> Base { Base(x) }
}
