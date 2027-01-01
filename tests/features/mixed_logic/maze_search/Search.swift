func shortestPath(in maze: Maze) -> [Cell]? {
    let moves = [(0, 1), (1, 0), (0, -1), (-1, 0)]
    var cameFrom: [Cell: Cell] = [:]
    var seen: Set<Cell> = [maze.start]
    var queue = [maze.start]
    var next = 0
    while next < queue.count {
        let cell = queue[next]
        next += 1
        if maze[cell] == "E" {
            var path = [cell]
            while let previous = cameFrom[path[path.count - 1]] {
                path.append(previous)
            }
            return path.reversed()
        }
        for (dr, dc) in moves {
            let step = Cell(row: cell.row + dr, column: cell.column + dc)
            guard let mark = maze[step], mark != "#", seen.insert(step).inserted else { continue }
            cameFrom[step] = cell
            queue.append(step)
        }
    }
    return nil
}

func solve(_ drawing: String) -> String {
    do {
        let maze = try Maze(drawing)
        guard let path = shortestPath(in: maze) else { return "no way out" }
        var picture = maze.rows
        for cell in path.dropFirst().dropLast() {
            picture[cell.row][cell.column] = "o"
        }
        return "\(path.count - 1) steps\n" + picture.map { String($0) }.joined(separator: "\n")
    } catch MazeError.unevenRow(let row, let width) {
        return "row \(row) has width \(width)"
    } catch {
        return "bad maze: \(error)"
    }
}
