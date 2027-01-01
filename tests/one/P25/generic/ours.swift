func boxFirst<T>(_: T.Type) -> WritableKeyPath<Box<T>, Int8> { \Box<T>.first }
func boxT<T>(_: T.Type) -> WritableKeyPath<Box<T>, T> { \Box<T>.t }
func boxLast<T>(_: T.Type) -> WritableKeyPath<Box<T>, Int> { \Box<T>.last }
func boxCount<T>(_: T.Type) -> KeyPath<Box<T>, Int> { \Box<T>.count }
func boxAt<T>(_: T.Type, _ i: Int) -> WritableKeyPath<Box<T>, T> { \Box<T>[at: i] }
func gboxT<T>(_: T.Type) -> ReferenceWritableKeyPath<GBox<T>, T> { \GBox<T>.t }
func gboxN<T>(_: T.Type) -> ReferenceWritableKeyPath<GBox<T>, Int> { \GBox<T>.n }
func gboxOpen<T>(_: T.Type) -> ReferenceWritableKeyPath<GBox<T>, Int> { \GBox<T>.open }
func subQ<T>(_: T.Type) -> ReferenceWritableKeyPath<Sub<T>, T> { \Sub<T>.q }
func shapeSides<T: Shape>(_: T.Type) -> KeyPath<T, Int> { \T.sides }
func shapeName<T: Shape>(_: T.Type) -> WritableKeyPath<T, String> { \T.name }
func arrayCount<T>(_: T.Type) -> KeyPath<[T], Int> { \[T].count }
func arrayAt<T>(_: T.Type, _ i: Int) -> WritableKeyPath<[T], T> { \[T][i] }
func dictCount<K: Hashable, V>(_: K.Type, _: V.Type) -> KeyPath<[K: V], Int> { \[K: V].count }
func lower<T: Comparable>(_: T.Type) -> KeyPath<Range<T>, T> { \Range<T>.lowerBound }
func stringCount() -> KeyPath<String, Int> { \String.count }
func lensX(_ l: Lens<Point>) -> Int { l.x }
func setLensY(_ l: inout Lens<Point>, _ y: Int) { l.y = y }
