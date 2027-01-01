import SwiftUI

struct Inbox: View {
    let owner: String
    let counts: [Int]

    var total: Int { counts.reduce(0, +) }

    var greeting: Greeting {
        Greeting(name: owner, unread: total)
    }

    var body: some View {
        ZStack {
            Color.gray
            greeting
        }
    }
}

struct Bars: View {
    var body: some View {
        VStack(spacing: 7) {
            Color.red.frame(width: 40, height: 20)
            HStack(spacing: 3) {
                Color.green.frame(width: 11, height: 5)
                Color.blue.frame(width: 50, height: 9)
            }
        }
    }
}
