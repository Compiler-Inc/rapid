// Each method is called through its own class and through the one above it.
func put<S: Source>(_ shelf: Shelf<S>, _ item: S.Item) -> String { shelf.put(item) }
func top<S: Source>(_ shelf: Shelf<S>) -> S.Item { shelf.top }
func at<S: Source>(_ shelf: Shelf<S>, _ n: Int) -> S.Item { shelf[n] }
func last<S: Source>(_ shelf: Shelf<S>, _ items: [S.Item]) -> S.Item? { shelf.last(items) }

func putWord<S: Source>(_ shelf: WordShelf<S>, _ item: String) -> String where S.Item == String { shelf.put(item) }
func topWord<S: Source>(_ shelf: WordShelf<S>) -> String where S.Item == String { shelf.top }
func wordAt<S: Source>(_ shelf: WordShelf<S>, _ n: Int) -> String where S.Item == String { shelf[n] }
func lastWord<S: Source>(_ shelf: WordShelf<S>, _ items: [String]) -> String? where S.Item == String { shelf.last(items) }

func written<S: Source>(_ f: Fixed<S>, _ item: String) -> String where S.Item == String { f.written(item) }
func plain<S: Source>(_ f: Fixed<S>, _ item: String) -> String where S.Item == String { f.plain(item) }
