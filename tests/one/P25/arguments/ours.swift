func empty(_ e: Empty) -> WritableKeyPath<V, Int> { \V[e] }
func big(_ b: B1024, _ s: String) -> WritableKeyPath<V, Int> { \V[big: b, Empty(), s] }
func anyInt(_ k: Int) -> WritableKeyPath<V, String> { \V[any: k] }
func anyText(_ k: String) -> WritableKeyPath<V, String> { \V[any: k] }
func anyRef(_ k: Ref) -> WritableKeyPath<V, String> { \V[any: k] }
func anyMaybe(_ k: Ref?) -> WritableKeyPath<V, String> { \V[any: k] }
func two(_ k: String, _ l: Int8) -> WritableKeyPath<V, String> { \V[two: k, l] }
func owt(_ k: Int8, _ l: String) -> WritableKeyPath<V, Int8> { \V[two: k, l] }
func mixed(_ x: Int8, _ o: Odd, _ y: Bool, _ r: Ref, _ c: Choice) -> WritableKeyPath<V, Int> { \V[x, o, y, r, c] }
func floats(_ f: Float, _ d: Double) -> KeyPath<V, Double> { \V[f, d] }
func object<T: Ref>(_ t: T) -> WritableKeyPath<V, String> { \V[any: t] }
func grid<T>(_: T.Type, _ r: Ref, _ s: String) -> WritableKeyPath<Grid<T>, T> { \Grid<T>[r, s] }
func gridKey<T>(_: T.Type, _ s: String) -> KeyPath<Grid<T>, String> { \Grid<T>[s] }
func gridTwice<T>(_: T.Type, _ r: Ref, _ s: String) -> WritableKeyPath<Grid<Grid<T>>, T> { \Grid<Grid<T>>[r, s][r, "inner"] }
func gridObject<T, U: Ref>(_: T.Type, _ u: U) -> KeyPath<Grid<T>, String> { \Grid<T>[u] }
