import Foundation
import os
import Synchronization

struct Contents: Codable, Equatable, Sendable {
    var setup: Setup?
    var marks: [String: Data] = [:]
    var cursors: [String: Date] = [:]
    var pending: Set<Int> = []
}

final class SavedFile: Sendable {
    private let url: URL
    private let contents = Mutex<Contents?>(nil)

    init(url: URL) {
        self.url = url
    }

    func read<Value: Sendable>(_ value: (Contents) -> Value) -> Value? {
        contents.withLock { contents in
            guard let loaded = contents ?? load() else {
                return nil
            }
            contents = loaded
            return value(loaded)
        }
    }

    func change(_ change: (inout Contents) -> Void) {
        contents.withLock { contents in
            guard var changed = contents ?? load() else {
                return
            }
            contents = changed
            change(&changed)
            if changed != contents, write(changed) {
                contents = changed
            }
        }
    }

    func clear() {
        contents.withLock { contents in
            contents = Contents()
            do {
                try FileManager.default.removeItem(at: url)
            } catch CocoaError.fileNoSuchFile {
                return
            } catch {
                Self.log.error("Not cleared: \(error.localizedDescription, privacy: .public)")
                _ = write(Contents())
            }
        }
    }

    private func load() -> Contents? {
        let data: Data
        do {
            data = try Data(contentsOf: url)
        } catch CocoaError.fileReadNoSuchFile {
            return Contents()
        } catch {
            Self.log.error("Can't be read: \(error.localizedDescription, privacy: .public)")
            return nil
        }
        do {
            return try PropertyListDecoder().decode(Contents.self, from: data)
        } catch {
            return Contents()
        }
    }

    private func write(_ contents: Contents) -> Bool {
        let encoder = PropertyListEncoder()
        encoder.outputFormat = .binary
        do {
            try makeFolder()
            let data = try encoder.encode(contents)
            try data.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
            return true
        } catch {
            Self.log.error("Not saved: \(error.localizedDescription, privacy: .public)")
            return false
        }
    }

    private func makeFolder() throws {
        let files = FileManager.default
        let folder = url.deletingLastPathComponent()
        guard !files.fileExists(atPath: folder.path) else {
            return
        }
        try files.createDirectory(at: folder, withIntermediateDirectories: true)
        let attributes: [FileAttributeKey: Any] = [.posixPermissions: 0o700]
        try files.setAttributes(attributes, ofItemAtPath: folder.path)
    }

    private static let log = Logger(subsystem: "station", category: "State")
}
