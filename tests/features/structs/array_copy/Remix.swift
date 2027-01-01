func remix(_ list: Playlist) -> Playlist {
    var copy = list
    copy.title += " (remix)"
    copy.lengths[0] = -1
    copy.add("outro", length: 45)
    return copy
}

func trim(_ list: inout Playlist) -> String {
    let before = list
    let removed = list.removeFirst()
    return "\(removed) \(before.tracks.count) \(list.tracks.count)"
}
