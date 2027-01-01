import SwiftUI

struct LaneList: View {
    var lanes: [Lane]

    var visible: [Lane] {
        lanes.filter { !$0.hidden }
    }

    var names: String {
        visible.map(\.name).joined(separator: ",")
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            ForEach(visible) { lane in
                LaneRow(lane: lane)
            }
        }
    }
}

struct Ruler: View {
    let marks: Int

    var body: some View {
        HStack(spacing: 2) {
            ForEach(0..<marks, id: \.self) { index in
                Color.black.frame(width: 1, height: CGFloat(index * 5))
            }
        }
    }
}
