// Local variables of which only accessors are left: wrapped ones, their projections and lazy ones.
@propertyWrapper struct Both { var wrappedValue: Int; var projectedValue: Int { get { 1 } set {} } }
@propertyWrapper struct Fixed { let wrappedValue: Int; var projectedValue: Int { 1 } }
@propertyWrapper struct Shared: Sendable { var wrappedValue: Int { get { 1 } nonmutating set {} } }
func at(_ f: @escaping @Sendable () -> Void) {}
func now(_ f: () -> Void) { f() }

func changed() { @Both var n = 0; at { n += 1 } }
func read() { @Both var n = 0; at { print(n) } }
func nested() { @Both var n = 0; at { now { print(n) } } }
func projected() { @Both var n = 0; at { print($n) } }
func fixed() { @Fixed var n = 0; at { print(n, $n) } }
func shared() { @Shared var n; at { n = 1 } }
func parameter(@Both n: Int) { at { print(n, $n) } }
func own() { @Both var n = 0; now { n += 1 }; at { @Both var k = 0; k += 1; print(k) } }
func late() { lazy var n = 3; at { print(n) } }
func lateHere() { lazy var n = 3; now { print(n) } }
func child() async { lazy var n = 3; async let m = n; print(await m) }
func computed() { var n: Int { get { 1 } set {} }; at { n = 2; print(n) } }
