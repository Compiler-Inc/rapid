import SwiftUI

struct Rows: View {
    let values: [Int]

    var body: some View {
        ForEach(Array(values.enumerated()), id: \.0) { offset, value in
            Text(String(value + offset))
        }
    }
}

print(Rows(values: [3, 4]).values.count)
