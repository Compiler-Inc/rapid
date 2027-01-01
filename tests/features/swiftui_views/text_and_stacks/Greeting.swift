import SwiftUI

struct Greeting: View {
    let name: String
    let unread: Int

    var line: String {
        return unread == 0 ? "Nothing new, \(name)" : "\(name) has \(unread) unread"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(line)
            HStack {
                Text(name)
                Spacer()
                Text("unread")
            }
        }
    }
}
