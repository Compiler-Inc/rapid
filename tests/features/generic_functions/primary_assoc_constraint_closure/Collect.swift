protocol ItemMarker {}

struct Item: ItemMarker {
    let label: String
}

func collectItems<
    ResultItem: ItemMarker,
    ResultList: Sequence<ResultItem>,
    ToolType
>(
    attachedTo item: some ItemMarker,
    tool: ToolType,
    build: (ToolType) throws -> ResultList?
) -> [ResultItem] {
    var out: [ResultItem] = []
    guard let list = try? build(tool) else { return out }
    for entry in list { out.append(entry) }
    return out
}

func runCollect(_ item: Item) -> [Item] {
    collectItems(attachedTo: item, tool: item.label) { _ in
        Optional<Item>(item).map { [$0] }
    }
}
