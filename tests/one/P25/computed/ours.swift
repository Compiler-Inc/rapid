func total() -> KeyPath<V, Int> { \V.total }
func first() -> WritableKeyPath<V, Int> { \V.first }
func shared() -> ReferenceWritableKeyPath<V, Int> { \V.shared }
func limited() -> KeyPath<V, Int> { \V.limited }
func watched() -> WritableKeyPath<V, Int> { \V.watched }
func action() -> WritableKeyPath<V, () -> Int> { \V.action }
func fixed() -> KeyPath<V, (Int) -> Int> { \V.fixed }
func at(_ i: Int) -> WritableKeyPath<V, Int> { \V[at: i] }
func three(_ s: String, _ n: Int8, _ a: [String]) -> KeyPath<V, String> { \V[name: s, times: n, more: a] }
func maybe(_ s: String?) -> WritableKeyPath<V, Int> { \V[maybe: s] }
func nodeV() -> ReferenceWritableKeyPath<Node, Int> { \Node.v }
func leafV() -> ReferenceWritableKeyPath<Leaf, Int> { \Leaf.v }
func title() -> ReferenceWritableKeyPath<Node, String> { \Node.title }
func count() -> KeyPath<Node, Int> { \Node.count }
func nodeWatched() -> ReferenceWritableKeyPath<Node, Int> { \Node.watched }
func next() -> ReferenceWritableKeyPath<Node, Node?> { \Node.next }
func last() -> ReferenceWritableKeyPath<Node, Node?> { \Node.last }
func handler() -> ReferenceWritableKeyPath<Node, () -> Int> { \Node.handler }
func act() -> ReferenceWritableKeyPath<Leaf, () -> Int> { \Leaf.act }
func key(_ s: String) -> ReferenceWritableKeyPath<Node, Int> { \Node[key: s] }
func nextKeyed(_ s: String) -> KeyPath<Node, Int?> { \Node.next?[key: s] }
