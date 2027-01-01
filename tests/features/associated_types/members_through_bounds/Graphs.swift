protocol Node { associatedtype Payload: Hashable; var payload: Payload { get } }
protocol Edge { associatedtype End: Node; var from: End { get }; var to: End { get } }
protocol Graph { associatedtype Link: Edge; associatedtype Links: Collection where Links.Element == Link; var links: Links { get } }
struct Town: Node { var payload: String }
struct Road: Edge { var from: Town, to: Town }
struct Map: Graph { var links: [Road] }
struct Spot: Node { var payload: Int }
struct Arrow: Edge { var from: Spot, to: Spot }
struct Net: Graph { var links: ArraySlice<Arrow> }
