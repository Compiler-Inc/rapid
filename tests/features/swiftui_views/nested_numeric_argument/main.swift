import SwiftUI

struct Row: View {
    let data: [Int]
    var body: some View {
        Text("row")
            .scaleEffect(1.0 - CGFloat(data.reversed().firstIndex(of: 9)!) * 0.03)
            .padding(.bottom, 2)
    }
}

let row = Row(data: [7, 9, 5])
print(row.data.count)
