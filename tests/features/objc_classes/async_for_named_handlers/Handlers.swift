import Foundation
import MapKit
import WebKit

/// Methods of headers that name their completion handler by an attribute with its place. It is not the first parameter.
final class Guide: NSObject, WKNavigationDelegate {
    private(set) var asked: [String] = []
    let answer: WKNavigationActionPolicy

    init(answer: WKNavigationActionPolicy) { self.answer = answer }

    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction) async -> WKNavigationActionPolicy {
        asked.append("before")
        await Task.yield()
        asked.append("after")
        return answer
    }
}

final class Tiles: MKTileOverlay {
    override func loadTile(at path: MKTileOverlayPath) async throws -> Data {
        await Task.yield()
        guard path.z < 3 else { throw URLError(.badURL) }
        return Data("\(path.x) \(path.y) \(path.z)".utf8)
    }
}

/// Asks as a header does: with a block, through the method of Objective-C.
@MainActor func policy(of guide: any WKNavigationDelegate) async -> Int {
    await withCheckedContinuation { done in
        guide.webView?(WKWebView(), decidePolicyFor: WKNavigationAction(), decisionHandler: { done.resume(returning: $0.rawValue) })
    }
}

func tile(_ x: Int, _ z: Int) async -> String {
    await withCheckedContinuation { done in
        Tiles(urlTemplate: nil).loadTile(at: MKTileOverlayPath(x: x, y: 5, z: z, contentScaleFactor: 1)) { data, error in
            done.resume(returning: data.map { String(decoding: $0, as: UTF8.self) } ?? "\((error as? URLError)?.code.rawValue ?? 0)")
        }
    }
}
