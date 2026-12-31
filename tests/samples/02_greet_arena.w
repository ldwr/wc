import std::io
import std::mem

/// Reads a single line of text from stdin into an arena-backed String.
fn read_name(alloc: &mut mem::Allocator) -> String!io::Error {
    io::write("Write your name: ")?
    var mut line = String::new(alloc)
    io::read_line(&mut line)?
    return line
}

fn main() -> ! {
    var mut arena = mem::Arena::new()
    defer arena.free()

    var name = read_name(&mut arena.allocator())?
    io::print("Hello, {name}.")
    return ok
}
