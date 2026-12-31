import std::io
import std::fs
import std::mem::{Arena, Allocator}

pub enum ParseError {
    EmptyInput,
    InvalidDigit(char),
    Overflow,
}

fn parsePositive(input: str) -> u64!ParseError {
    if input.len == 0 {
        return err(ParseError::EmptyInput)
    }
    var mut acc: u64 = 0
    for ch in input.chars() {
        var digit = match ch {
            '0'..='9' => (ch as u64) - ('0' as u64),
            _ => return err(ParseError::InvalidDigit(ch)),
        }
        acc = acc * 10 + digit
    }
    return acc
}

fn loadConfig(alloc: &mut Allocator, path: str) -> u64! {
    var mut file = fs::open(path)?
    defer file.close()

    var buf = alloc.alloc_bytes(256)?
    errdefer alloc.free_bytes(buf)

    var raw = file.read_to_str(buf)?
    var port = parsePositive(raw) catch |e| {
        io::eprint("using fallback port due to parse error: {e}")
        8080
    }
    return port
}
