func count1<T>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func count2<T: P>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func count3<T: Q>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func count4<T: P & Q>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func count5<A, T>(_: A.Type, _: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func count6() -> KeyPath<Box<Int>, Int> { \Box<Int>.count }
func inner<T: P>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.inner }
func innerA<A, B: P>(_: A.Type, _: B.Type) -> WritableKeyPath<Outer<A>.Inner<B>, A> { \Outer<A>.Inner<B>.a }
func innerN<A, B: P>(_: A.Type, _: B.Type) -> WritableKeyPath<Outer<A>.Inner<B>, Int> { \Outer<A>.Inner<B>.n }
func innerBoth<A, B: P>(_: A.Type, _: B.Type) -> KeyPath<Outer<A>.Inner<B>, String> { \Outer<A>.Inner<B>.both }
func innerKey<A, B: P>(_: A.Type, _: B.Type, _ k: String) -> WritableKeyPath<Outer<A>.Inner<B>, A> { \Outer<A>.Inner<B>[k] }
func through<A>(_: A.Type) -> WritableKeyPath<Outer<A>, Int> { \Outer<A>.inner.b.p }
func manyF<A: P, B: P, C: P, D: P, E, F>(_: Many<A, B, C, D, E, F>.Type) -> WritableKeyPath<Many<A, B, C, D, E, F>, F> { \Many<A, B, C, D, E, F>.f }
func manyAll<A: P, B: P, C: P, D: P, E, F>(_: Many<A, B, C, D, E, F>.Type) -> WritableKeyPath<Many<A, B, C, D, E, F>, String> { \Many<A, B, C, D, E, F>.all }
func manyKey<A: P, B: P, C: P, D: P, E, F>(_: Many<A, B, C, D, E, F>.Type, _ k: String) -> WritableKeyPath<Many<A, B, C, D, E, F>, F> { \Many<A, B, C, D, E, F>[k] }
func inheritedP<T: R>(_: T.Type) -> WritableKeyPath<T, Int> { \T.p }
func firstItem<T: R>(_: T.Type) -> WritableKeyPath<T, T.Item> { \T.first }
func lastHash<T: R>(_: T.Type) -> KeyPath<T, Int> { \T.last.hashValue }
func funInt() -> WritableKeyPath<Fun<Int>, (Int) -> Int> { \Fun<Int>.f }
func funT<T>(_: T.Type) -> WritableKeyPath<Fun<T>, (T) -> T> { \Fun<T>.f }
func funN<T>(_: T.Type) -> WritableKeyPath<Fun<T>, Int> { \Fun<T>.n }
func tuple<T>(_: T.Type) -> WritableKeyPath<(T, Int, last: T), T> { \(T, Int, last: T).last }
func boxedFun() -> WritableKeyPath<Box<() -> Int>, () -> Int> { \Box<() -> Int>.t }
