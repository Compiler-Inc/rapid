import SwiftUI

struct Lane: Identifiable {
    let id: Int
    var name: String
    var length: CGFloat
    var hidden = false
}

struct LaneRow: View {
    let lane: Lane

    var body: some View {
        Color.blue.frame(width: lane.length, height: 10)
    }
}
