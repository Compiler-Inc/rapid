protocol Counting: AnyObject {
    init(start: Int) throws
    var value: Int { get set }
    static var limit: Int { get }
    func reset() throws
}
