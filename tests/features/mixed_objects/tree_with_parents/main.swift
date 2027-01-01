var root: TreeNode? = sampleTree()
if let root {
    for line in listing(root) { print(line) }
    print(find("sea", in: root)?.path ?? "missing", find("dog", in: root) == nil)
}
var photos: TreeNode? = root.flatMap { find("photos", in: $0) }
if let root, let photos {
    print(root.remove(photos)?.name ?? "not a child", root.remove(photos) == nil)
    print(root.size, photos.path, photos.depth)
}
print("dropping photos")
photos = nil
root?.add(FileNode("song", bytes: 4000))
print(root.map { listing($0) } ?? [])
print("dropping root")
root = nil
print("end")
