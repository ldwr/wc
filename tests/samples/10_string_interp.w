import std::io

fn formatPair(k: str, v: i64) -> str {
    return "{k}={v}"
}

fn main() -> ! {
    var count: i64 = 42
    var raw = `C:\Users\dev\raw\{not_interpolated}`
    io::print("Braces: {{literal}} and count = {count + 1}")
    io::print("Nested: {formatPair("answer", count)}")
    io::print("Raw path: {raw}")
    return ok
}
