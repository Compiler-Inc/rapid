// Which protocols a type conforms to (A), and what its member types are (B).
import Foundation

struct Plain { var n: Int }
struct Same: Equatable { var n: Int }
struct Key: Hashable, Sendable { var n: Int }
struct Coded: Codable, Comparable { var n: Int; static func < (a: Coded, b: Coded) -> Bool { a.n < b.n } }
struct Closure { var f: () -> Void }
enum Simple { case a, b }
enum Payload { case a(Int), b }
enum Raw: String, CaseIterable { case a, b }
enum Failure: Error { case a }
final class Object { var n = 0 }
class Base: Equatable { static func == (a: Base, b: Base) -> Bool { a === b } }
final class Derived: Base {}
final class Own: NSObject {}
class Crate<T> { var t: T; init(t: T) { self.t = t } }
extension Crate: CustomStringConvertible { var description: String { "" } }
final class Boxes<U>: Crate<[U]> {}
actor Worker {}
protocol Shape {}
protocol Named: Hashable { associatedtype Name: StringProtocol }
struct Label: Named { typealias Name = Substring }
struct Pair<A, B> { var a: A; var b: B }
extension Pair: Equatable where A: Equatable, B: Equatable {}
extension Pair: Hashable where A: Hashable, B: Hashable {}
struct Count: Sequence, IteratorProtocol { var n = 0; mutating func next() -> Int? { nil } }
struct Words: Sequence { func makeIterator() -> AnyIterator<String> { AnyIterator { nil } } }
struct Bag<T>: Collection {
    var items: [T]
    var startIndex: Int { 0 }
    var endIndex: Int { 0 }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> T { items[i] }
}
struct Row: RandomAccessCollection {
    var startIndex: Int { 0 }
    var endIndex: Int { 0 }
    subscript(i: Int) -> Key { Key(n: i) }
}

typealias A001 = Int
typealias A002 = UInt8
typealias A003 = Double
typealias A004 = Bool
typealias A005 = String
typealias A006 = Character
typealias A007 = Substring
typealias A008 = Never
typealias A009 = Void
typealias A010 = Any
typealias A011 = AnyObject
typealias A012 = [Int]
typealias A013 = [Plain]
typealias A014 = [Same]
typealias A015 = [() -> Void]
typealias A016 = [[Int]]
typealias A017 = Int?
typealias A018 = Plain?
typealias A019 = Coded?
typealias A020 = [Key: Int]
typealias A021 = [String: Plain]
typealias A022 = Set<Int>
typealias A023 = Set<Key>
typealias A024 = Range<Int>
typealias A025 = Range<Double>
typealias A026 = ClosedRange<String>
typealias A027 = ClosedRange<UInt8>
typealias A028 = PartialRangeFrom<Int>
typealias A029 = PartialRangeUpTo<Int>
typealias A030 = ArraySlice<Plain>
typealias A031 = ContiguousArray<Same>
typealias A032 = Slice<[Int]>
typealias A033 = Slice<Set<Int>>
typealias A034 = ReversedCollection<[Int]>
typealias A035 = LazySequence<[Int]>
typealias A036 = LazyMapSequence<[Int], String>
typealias A037 = LazyFilterSequence<[Int]>
typealias A038 = EnumeratedSequence<[Int]>
typealias A039 = Zip2Sequence<[Int], String>
typealias A040 = Result<Int, Failure>
typealias A041 = Result<Plain, Failure>
typealias A042 = (Int, String)
typealias A043 = (Int, Plain)
typealias A044 = () -> Void
typealias A045 = @Sendable () -> Void
typealias A046 = Int.Type
typealias A047 = any Error
typealias A048 = any Shape
typealias A049 = any Hashable
typealias A050 = AnyHashable
typealias A051 = Plain
typealias A052 = Same
typealias A053 = Key
typealias A054 = Coded
typealias A055 = Closure
typealias A056 = Simple
typealias A057 = Payload
typealias A058 = Raw
typealias A059 = Failure
typealias A060 = Object
typealias A061 = Base
typealias A062 = Derived
typealias A063 = Worker
typealias A064 = Label
typealias A065 = Pair<Int, String>
typealias A066 = Pair<Int, Plain>
typealias A067 = Pair<Same, Same>
typealias A068 = Count
typealias A069 = Words
typealias A070 = Bag<Int>
typealias A071 = Row
typealias A072 = StaticString
typealias A073 = Unicode.Scalar
typealias A074 = String.Index
typealias A075 = Dictionary<String, Int>.Keys
typealias A076 = Dictionary<String, Int>.Values
typealias A077 = AnySequence<Int>
typealias A078 = AnyIterator<Int>
typealias A079 = CollectionOfOne<Int>
typealias A080 = EmptyCollection<Int>
typealias A081 = Repeated<String>
typealias A082 = StrideTo<Double>
typealias A083 = JoinedSequence<[[Int]]>
typealias A084 = FlattenSequence<[[Int]]>
typealias A085 = UnsafePointer<Int>
typealias A086 = UnsafeBufferPointer<Int>
typealias A087 = ObjectIdentifier
typealias A088 = KeyPath<Plain, Int>
typealias A089 = Mirror
typealias A090 = Hasher
typealias A091 = CollectionDifference<Int>
typealias A092 = Int128
typealias A093 = SIMD4<Float>
typealias A094 = Duration
typealias A095 = ContinuousClock
typealias A096 = Task<Int, Never>
typealias A097 = AsyncStream<Int>
typealias B001 = [Int].Element
typealias B002 = [Int].Index
typealias B003 = [Int].SubSequence
typealias B004 = [Int].Indices
typealias B005 = [Int].Iterator
typealias B006 = [Int].Iterator.Element
typealias B007 = [Int].SubSequence.SubSequence
typealias B008 = [Int].SubSequence.Element
typealias B009 = String.Element
typealias B010 = String.Index
typealias B011 = String.SubSequence
typealias B012 = String.Indices
typealias B013 = String.Iterator
typealias B014 = String.UTF8View
typealias B015 = String.UTF8View.Element
typealias B016 = String.UTF16View.SubSequence
typealias B017 = String.UnicodeScalarView.Element
typealias B018 = Substring.SubSequence
typealias B019 = [String: Int].Element
typealias B020 = [String: Int].Key
typealias B021 = [String: Int].Value
typealias B022 = [String: Int].Index
typealias B023 = [String: Int].Keys
typealias B024 = [String: Int].Keys.Element
typealias B025 = [String: Int].Values.Element
typealias B026 = [String: Int].SubSequence
typealias B027 = [String: Int].Iterator
typealias B028 = [String: Int].Indices
typealias B029 = Set<Int>.Element
typealias B030 = Set<Int>.Index
typealias B031 = Set<Int>.Iterator
typealias B032 = Set<Int>.SubSequence
typealias B033 = Range<Int>.Element
typealias B034 = Range<Int>.Index
typealias B035 = Range<Int>.SubSequence
typealias B036 = Range<Int>.Indices
typealias B037 = Range<Int>.Bound
typealias B038 = Range<Int>.Iterator
typealias B039 = ClosedRange<Int>.Index
typealias B040 = ClosedRange<Int>.Element
typealias B041 = ClosedRange<Int>.SubSequence
typealias B042 = ArraySlice<Int>.SubSequence
typealias B043 = Slice<Set<Int>>.Element
typealias B044 = Slice<Set<Int>>.Index
typealias B045 = Slice<Set<Int>>.SubSequence
typealias B046 = ReversedCollection<[Int]>.Element
typealias B047 = ReversedCollection<[Int]>.Index
typealias B048 = EnumeratedSequence<[String]>.Element
typealias B049 = Zip2Sequence<[Int], [String: Bool]>.Element
typealias B050 = LazyMapSequence<[Int], String>.Element
typealias B051 = LazySequence<[Int]>.Elements
typealias B052 = LazySequence<[Int]>.Element
typealias B053 = LazyFilterSequence<Set<Int>>.Element
typealias B054 = Int.Stride
typealias B055 = Int.Magnitude
typealias B056 = Int8.Magnitude
typealias B057 = Double.Stride
typealias B058 = Int.IntegerLiteralType
typealias B059 = String.StringLiteralType
typealias B060 = [Int].ArrayLiteralElement
typealias B061 = Count.Element
typealias B062 = Count.Iterator
typealias B063 = Words.Element
typealias B064 = Words.Iterator
typealias B065 = Bag<String>.Element
typealias B066 = Bag<String>.Index
typealias B067 = Bag<String>.SubSequence
typealias B068 = Bag<String>.Indices
typealias B069 = Bag<String>.Iterator
typealias B070 = Row.Element
typealias B071 = Row.Index
typealias B072 = Row.Indices
typealias B073 = Row.SubSequence
typealias B074 = Row.SubSequence.Indices
typealias B075 = Label.Name
typealias B076 = Raw.RawValue
typealias B077 = Raw.AllCases
typealias B078 = CollectionOfOne<Int>.Element
typealias B079 = AnyCollection<Int>.SubSequence
typealias B080 = StrideTo<Double>.Element
typealias B081 = FlattenSequence<[[Int]]>.Element
typealias B082 = JoinedSequence<[[Int]]>.Element
typealias B083 = Repeated<String>.Element
typealias B084 = AsyncStream<Int>.Element
typealias B085 = SIMD4<Float>.Scalar
typealias B086 = ContinuousClock.Instant
typealias B087 = ContinuousClock.Duration
typealias B088 = ReversedCollection<Range<Int>>.SubSequence
typealias A098 = KeyPath<Plain, [Int]>
typealias A099 = ReferenceWritableKeyPath<Object, Int>
typealias A100 = PartialKeyPath<Plain>
typealias A101 = ManagedBuffer<Int, Int>
typealias A102 = NSObject
typealias A103 = NSMutableArray
typealias A104 = NSMutableDictionary
typealias A105 = NSMutableString
typealias A106 = NSDecimalNumber
typealias A107 = UnitLength
typealias A108 = NSCache<NSString, NSNumber>
typealias A109 = JSONDecoder
typealias A110 = Own
typealias A111 = Crate<Int>
typealias A112 = Boxes<Int>
typealias A113 = Measurement<UnitLength>
typealias A114 = Data
typealias A115 = Date
typealias A116 = URL
typealias A117 = IndexPath
typealias A118 = any NSCopying
typealias B089 = NSMutableArray.Element
typealias B090 = NSArray.Iterator
typealias B091 = NSMutableDictionary.Element
typealias B092 = Data.Index
typealias B093 = Data.SubSequence
typealias B094 = IndexPath.Element
typealias B095 = Data.Iterator
typealias B096 = Data.Indices
