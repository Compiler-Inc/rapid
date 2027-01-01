protocol P1 {
    associatedtype X = Int
    func getX() -> X
}
protocol P2: P1 {
    associatedtype X = String
}
protocol P3: P2 {}
struct Bad: P3 {
    func getX() -> Double { 3.5 }
}
