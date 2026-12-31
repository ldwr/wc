import std::io
import std::fs
import std::mem::{Arena, Allocator}

pub struct MatchResult {
    pub line_num: usize,
    pub text: str,
}

fn searchLine(line: str, needle: str) -> bool {
    if needle.len == 0 {
        return true
    }
    return line.contains(needle)
}

fn grepFile(alloc: &mut Allocator, path: str, needle: str) -> usize! {
    var mut file = fs::open(path)?
    defer file.close()

    var content = file.read_all(alloc)?
    var mut hits: usize = 0
    var mut line_num: usize = 0

    for line in content.lines() {
        line_num += 1
        if searchLine(line, needle) {
            io::print("{path}:{line_num}: {line}")
            hits += 1
        }
    }
    return hits
}

fn main() -> ! {
    var mut arena = Arena::new()
    defer arena.free()

    var hits = grepFile(&mut arena.allocator(), "README.md", "W")?
    io::print("Found {hits} matching line(s).")
    return ok
}
